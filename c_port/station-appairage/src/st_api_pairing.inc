/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Routes `/api/pairing/…` (lot A, tranche 2, appairage) : start, discover, poll, cancel,
 * restart. Une seule démarche à la fois (`PairingFlow`), tenue par l'API ; « occupée » pendant un
 * appel au hub (`try_lock` du Rust : 409 pairing_busy). Inclus par st_api.c après
 * st_api_apply.inc. */

struct st_pairing_flow {
    st_pair_session *session;
    char **pipelines;
    size_t np;
    bool replace, installed;
    char expected[65];
    sj *decision;
};

static void flow_free(st_pairing_flow *f)
{
    if (!f) return;
    st_pair_session_free(f->session);
    for (size_t i = 0; i < f->np; i++) free(f->pipelines[i]);
    free(f->pipelines);
    sj_free(f->decision);
    free(f);
}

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

/* ---- start --------------------------------------------------------------------------------- */
typedef struct {
    st_api *a;
    st_later *l;
    char *url, *hub;
    char **ids;
    size_t n;
    bool replace;
    char expected[65];
} pstart_t;

static void pstart_free(pstart_t *p)
{
    free(p->url);
    free(p->hub);
    for (size_t i = 0; i < p->n; i++) free(p->ids[i]);
    free(p->ids);
    free(p);
}

static void pstart_end(pstart_t *p, st_resp *out)
{
    st_later *l = p->l;
    pstart_free(p);
    later_finish(l, out);
}

static void pstart_session(void *arg, st_pair_session *s, bool busy, const char *e)
{
    pstart_t *p = arg;
    st_api *a = p->a;
    a->pairing_busy = false;
    st_resp out = {0};
    if (!s) {
        if (busy) {
            err(&out, 429, "hub_busy", e, true);
        } else {
            fprintf(stderr, "appairage non ouvert (%s) : %s\n", p->url, e);
            const char *code;
            ge_ds msg = {0};
            bool retry;
            st_pair_explain(e, &code, &msg, &retry);
            sj *o = sj_obj();
            if (o && sj_set(o, "error", sj_str(msg.s ? msg.s : "")) && sj_set(o, "code", sj_str(code)) &&
                sj_set(o, "retryable", sj_bool(retry)) && sj_set(o, "detail", sj_str(e)) &&
                sj_set(o, "retry_after_s", sj_null()) && sj_set(o, "request_id", sj_null()))
                json_resp(&out, 502, o);
            else {
                sj_free(o);
                err(&out, 500, "internal", "mémoire épuisée", true);
            }
            ge_ds_free(&msg);
        }
        pstart_end(p, &out);
        return;
    }
    st_pairing_flow *f = calloc(1, sizeof *f);
    sj *o = sj_obj(), *ids = sj_arr();
    bool ok = f && o && ids;
    for (size_t i = 0; ok && i < p->n; i++) ok = sj_push(ids, sj_str(p->ids[i]));
    if (ok) {
        *f = (st_pairing_flow){s, p->ids, p->n, p->replace, false, {0}, nullptr};
        memcpy(f->expected, p->expected, sizeof f->expected);
        p->ids = nullptr;
        p->n = 0;
        a->flow = f;
        ok = sj_set(o, "state", sj_str("pending")) && sj_set(o, "code", sj_str(st_pair_session_code(s))) &&
             sj_set(o, "url", sj_str(p->url)) && sj_set(o, "hub", sj_str(p->hub)) && sj_set(o, "pipelines", ids);
        ids = nullptr;
    } else {
        free(f);
        st_pair_session_free(s);
    }
    sj_free(ids);
    if (ok)
        json_resp(&out, 200, o);
    else {
        sj_free(o);
        err(&out, 500, "internal", "mémoire épuisée", true);
    }
    pstart_end(p, &out);
}

/* Récepteur débranché : toutes ses entrées absentes ou désactivées, au moins une absente. */
static bool unplugged(const sj *snap, const char *id)
{
    const sj *ps = sj_get(snap, "pipelines");
    for (size_t i = 0; ps && i < sj_len(ps); i++) {
        const sj *p = sj_at(ps, i);
        const char *s;
        size_t n;
        if (!(sj_as_str(sj_get(p, "id"), &s, &n) && n == strlen(id) && memcmp(s, id, n) == 0)) continue;
        const sj *ins = sj_get(p, "inputs");
        if (!ins || ins->kind != SJ_ARR) return false;
        bool any = false, all = true;
        for (size_t k = 0; k < ins->a.n; k++) {
            const sj *st = sj_get(ins->a.v[k], "state");
            bool absent = st && sj_as_str(st, &s, &n) && n == 6 && memcmp(s, "absent", 6) == 0;
            bool disabled = st && sj_as_str(st, &s, &n) && n == 8 && memcmp(s, "disabled", 8) == 0;
            any |= absent;
            all &= absent || disabled;
        }
        return any && all;
    }
    return false;
}

static void pstart_resolved(void *arg, st_pair_found *fnd, const char *e)
{
    pstart_t *p = arg;
    st_api *a = p->a;
    st_resp out = {0};
    if (!fnd) {
        bool invalid = strstr(e, "illisible") || strstr(e, "identifiant");
        err(&out, invalid ? 422 : 502, invalid ? "hub_address_invalid" : "hub_not_found", e, !invalid);
        pstart_end(p, &out);
        return;
    }
    free(p->url);
    p->url = st_strdup(fnd->url);
    p->hub = st_strdup(fnd->name);
    if (!p->url || !p->hub) {
        err(&out, 500, "internal", "mémoire épuisée", true);
        pstart_end(p, &out);
        return;
    }
    if (a->pairing_busy) {
        err(&out, 409, "pairing_busy", "appairage en cours", true);
        pstart_end(p, &out);
        return;
    }
    if (a->flow) {
        err(&out, 409, "pairing_exists", "annulez la demande précédente", false);
        pstart_end(p, &out);
        return;
    }
    size_t n = 0;
    char *text = st_read_small(a->config_path, 64u << 20, &n);
    st_config cfg;
    if (!text || !ge_utf8_valid(text, n) || !st_config_parse(text, n, &cfg)) {
        free(text);
        err(&out, 422, "config_invalid", "configuration illisible", false);
        pstart_end(p, &out);
        return;
    }
    free(text);
    sj *snap = st_shared_snapshot(a->shared, st_now_ms());
    size_t k = 0;
    for (size_t i = 0; i < p->n; i++) {
        if (snap && unplugged(snap, p->ids[i]))
            free(p->ids[i]);
        else
            p->ids[k++] = p->ids[i];
    }
    p->n = k;
    sj_free(snap);
    const char *first = cfg.n_pipelines ? cfg.pipelines[0].id : "";
    bool unknown = false, linked = false;
    for (size_t i = 0; i < p->n; i++) {
        bool found = false;
        for (size_t j = 0; j < cfg.n_pipelines; j++) found |= strcmp(cfg.pipelines[j].id, p->ids[i]) == 0;
        unknown |= !found;
        for (size_t j = 0; j < cfg.n_hub; j++)
            linked |= strcmp(cfg.hub[j].pipeline ? cfg.hub[j].pipeline : first, p->ids[i]) == 0;
    }
    if (p->n == 0 || p->n > 16) {
        err(&out, 422, "pipeline_invalid", "cocher au moins un récepteur branché", false);
    } else if (unknown) {
        err(&out, 422, "pipeline_invalid", "chaîne inconnue", false);
    } else if (!p->replace && linked) {
        err(&out, 409, "replace_confirmation_required", "confirmez le remplacement de la liaison", false);
    } else if (!st_config_fingerprint(&cfg, p->expected)) {
        err(&out, 422, "config_invalid", "configuration invalide", false);
    }
    if (out.status) {
        st_config_free(&cfg);
        pstart_end(p, &out);
        return;
    }
    sj *extra = st_pair_request_extra(&cfg, p->ids, p->n);
    st_config_free(&cfg);
    st_pair_remember(a->dir, p->url);
    a->pairing_busy = true;
    st_pair_session_start(a->base, p->url, a->cfg->name ? a->cfg->name : "", extra, pstart_session, p);
    sj_free(extra);
}

static void pairing_start(ctx_t *c, st_resp *out)
{
    static const sf_field F[] = {{"url", SF_STRING, false}, {"pipeline", SF_STRING, true}, {"replace", SF_BOOL, true}};
    sf_value b[3];
    sj *v;
    if (!json_value(c, "PairingStart", F, 3, b, &v, out)) return;
    static const char *const OK[] = {"url", "pipeline", "pipelines", "code", "replace"};
    const sj *pl = sj_get(v, "pipelines");
    bool pl_ok = !pl || pl->kind == SJ_ARR;
    for (size_t i = 0; pl_ok && pl && i < pl->a.n; i++) pl_ok = pl->a.v[i]->kind == SJ_STR;
    st_api *a = c->a;
    if (!known_fields(v, OK, 5, out)) {
    } else if (!pl_ok) {
        data_refused(out, "pipelines: invalid type");
    } else if (need_login(c, out)) {
    } else if (ge_sv_trim(ge_sv_of(b[0].s, b[0].sn)).n == 0) {
        err(out, 422, "hub_address_missing",
            "adresse du hub manquante : l'indiquer, par exemple 192.0.2.8 ou hub.exemple.fr", false);
    } else if (!a->base) {
        err(out, 503, "unavailable", "boucle absente", true);
    } else {
        pstart_t *p = calloc(1, sizeof *p);
        size_t cap = (pl ? pl->a.n : 0) + 1;
        if (p) p->ids = calloc(cap, sizeof *p->ids);
        st_later *l = p && p->ids ? later_new(c, out) : nullptr;
        if (!l) {
            if (p) free(p->ids);
            free(p);
            if (!out->deferred) err(out, 500, "internal", "mémoire épuisée", true);
        } else {
            p->a = a;
            p->l = l;
            p->url = st_strndup(b[0].s, b[0].sn);
            p->replace = b[2].b;
            for (size_t i = 0; i < cap; i++) {
                const char *s;
                size_t n;
                if (i + 1 < cap) {
                    (void)sj_as_str(pl->a.v[i], &s, &n);
                } else {
                    s = b[1].s ? b[1].s : "";
                    n = b[1].s ? b[1].sn : 0;
                }
                ge_sv t = ge_sv_trim(ge_sv_of(s, n));
                bool dup = t.n == 0;
                for (size_t j = 0; !dup && j < p->n; j++) dup = strlen(p->ids[j]) == t.n && memcmp(p->ids[j], t.p, t.n) == 0;
                if (!dup) p->ids[p->n++] = st_strndup(t.p, t.n);
            }
            st_pair_resolve(a->base, p->url ? p->url : "", pstart_resolved, p);
        }
    }
    sj_free(v);
    st_serde_values_free(b, 3);
}

/* ---- discover ------------------------------------------------------------------------------- */
typedef struct {
    st_api *a;
    st_later *l;
} pdisc_t;

static void pdisc_done(void *arg, sj *found)
{
    pdisc_t *d = arg;
    st_resp out = {0};
    sj *v = st_pair_hint(d->a->dir, d->a->cfg);
    if (v && found && sj_set(v, "found", found)) {
        json_resp(&out, 200, v);
        hdr(&out, "cache-control", "no-store");
    } else {
        sj_free(v);
        sj_free(found);
        err(&out, 500, "internal", "mémoire épuisée", true);
    }
    st_later *l = d->l;
    free(d);
    later_finish(l, &out);
}

static void pairing_discover(ctx_t *c, st_resp *out)
{
    if (need_login(c, out)) return;
    if (!c->a->base) {
        err(out, 503, "unavailable", "boucle absente", true);
        return;
    }
    pdisc_t *d = calloc(1, sizeof *d);
    st_later *l = d ? later_new(c, out) : nullptr;
    if (!l) {
        free(d);
        return;
    }
    *d = (pdisc_t){c->a, l};
    st_pair_discover(c->a->base, pdisc_done, d);
}

/* ---- poll ---------------------------------------------------------------------------------- */
typedef struct {
    st_api *a;
    st_later *l;
} ppoll_t;

static void ppoll_end(ppoll_t *p, st_resp *out)
{
    p->a->pairing_busy = false;
    st_later *l = p->l;
    free(p);
    later_finish(l, out);
}

static void ppoll_confirmed(void *arg, const char *e, const char *state)
{
    (void)state;
    ppoll_t *p = arg;
    st_api *a = p->a;
    st_resp out = {0};
    if (e) {
        sj *o = sj_obj();
        if (o && sj_set(o, "state", sj_str("confirmation_pending")) && sj_set(o, "saved", sj_bool(true)))
            json_resp(&out, 202, o);
        else
            sj_free(o);
        ppoll_end(p, &out);
        return;
    }
    st_pairing_flow *f = a->flow;
    sj *decision = f->decision ? f->decision : sj_null();
    f->decision = nullptr;
    flow_free(f);
    a->flow = nullptr;
    restart_later(a, "liaison au hub enregistrée");
    sj *o = sj_obj();
    if (o && sj_set(o, "state", sj_str("done")) && sj_set(o, "saved", sj_bool(true)) &&
        sj_set(o, "restart_in_s", sj_u64(2)) && sj_set(o, "decision", decision))
        json_resp(&out, 200, o);
    else
        sj_free(o);
    ppoll_end(p, &out);
}

static void ppoll_polled(void *arg, int rc, char *state, sj *meta, st_pair_binding *b, const char *e)
{
    ppoll_t *p = arg;
    st_api *a = p->a;
    st_pairing_flow *f = a->flow;
    st_resp out = {0};
    if (rc) {
        fprintf(stderr, "suivi de l'appairage : %s\n", e);
        ge_ds m = {0};
        st_ds_printf(&m, "suivi indisponible ou demande expirée : %s", e);
        err(&out, 502, "pairing_poll_failed", m.s ? m.s : "", true);
        ge_ds_free(&m);
        ppoll_end(p, &out);
        return;
    }
    if (!b) {
        sj *o = sj_obj();
        if (o && sj_set(o, "state", sj_str(state)) && sj_set(o, "code", sj_str(st_pair_session_code(f->session))) &&
            sj_set(o, "decision", meta))
            json_resp(&out, 200, o);
        else {
            sj_free(o);
            err(&out, 500, "internal", "mémoire épuisée", true);
        }
        free(state);
        ppoll_end(p, &out);
        return;
    }
    free(state);
    sj_free(f->decision);
    f->decision = meta;
    if (!st_write_permit_acquire()) {
        err(&out, 409, "write_busy", "écriture en cours", true);
    } else {
        st_hub_paired hp;
        int r = st_pair_paired_change(a->cfg, edition_mode_of(a), f->pipelines, f->np, f->replace, f->expected, b, &hp);
        if (r != 1) {
            st_write_permit_release();
            err(&out, 422, "pairing_install_refused",
                "liaison non enregistrée : le hub a rendu des récepteurs inattendus", false);
        } else {
            ge_ds backup = {0}, what = {0}, er = {0};
            if (st_settings_rewrite_paired(a->config_path, edition_mode_of(a), &hp, &backup, &what, &er) != 0) {
                st_write_permit_release();
                fprintf(stderr, "liaison appairée non enregistrée : %s\n", er.s ? er.s : "");
                err(&out, 422, "pairing_install_refused", "liaison non enregistrée : vérifier la configuration", false);
            } else {
                f->installed = true;
                st_settings_journal_at(a->dir, what.s ? what.s : "", backup.s ? backup.s : "", -1);
            }
            ge_ds_free(&backup);
            ge_ds_free(&what);
            ge_ds_free(&er);
            st_hub_paired_free(&hp);
        }
    }
    st_pair_binding_free(b);
    free(b);
    if (out.status) {
        ppoll_end(p, &out);
        return;
    }
    st_pair_session_confirm(f->session, ppoll_confirmed, p);
}

static void pairing_poll(ctx_t *c, st_resp *out)
{
    if (!pairing_action(c, out)) return;
    st_api *a = c->a;
    if (a->pairing_busy) {
        err(out, 409, "pairing_busy", "appairage en cours", true);
        return;
    }
    st_pairing_flow *f = a->flow;
    if (!f) {
        err(out, 404, "no_pairing", "aucune demande", false);
        return;
    }
    if (!f->installed && st_pair_session_expired(f->session)) {
        sj *o = sj_obj();
        if (o && sj_set(o, "state", sj_str("expired")))
            json_resp(out, 200, o);
        else
            sj_free(o);
        return;
    }
    ppoll_t *p = calloc(1, sizeof *p);
    st_later *l = p ? later_new(c, out) : nullptr;
    if (!l) {
        free(p);
        return;
    }
    *p = (ppoll_t){a, l};
    a->pairing_busy = true;
    if (!f->installed)
        st_pair_session_poll(f->session, ppoll_polled, p);
    else
        st_pair_session_confirm(f->session, ppoll_confirmed, p);
}

/* ---- cancel, restart ----------------------------------------------------------------------- */
typedef struct {
    st_api *a;
    st_later *l;
    st_pairing_flow *f;
} pcancel_t;

static void pcancel_done(void *arg, const char *e, const char *state)
{
    (void)state;
    pcancel_t *p = arg;
    if (e) fprintf(stderr, "annulation de l'appairage non transmise au hub : %s\n", e);
    p->a->pairing_busy = false;
    flow_free(p->f);
    st_resp out = {0};
    sj *o = sj_obj();
    if (o && sj_set(o, "state", sj_str("cancelled")))
        json_resp(&out, 200, o);
    else
        sj_free(o);
    st_later *l = p->l;
    free(p);
    later_finish(l, &out);
}

static void pairing_cancel(ctx_t *c, st_resp *out)
{
    if (!pairing_action(c, out)) return;
    st_api *a = c->a;
    if (a->pairing_busy) {
        err(out, 409, "pairing_busy", "appairage en cours", true);
        return;
    }
    if (a->flow && a->flow->installed) {
        err(out, 409, "already_saved", "liaison enregistrée : confirmation en attente", true);
        return;
    }
    st_pairing_flow *f = a->flow;
    a->flow = nullptr;
    if (!f || !a->base) {
        flow_free(f);
        sj *o = sj_obj();
        if (o && sj_set(o, "state", sj_str("cancelled")))
            json_resp(out, 200, o);
        else
            sj_free(o);
        return;
    }
    pcancel_t *p = calloc(1, sizeof *p);
    st_later *l = p ? later_new(c, out) : nullptr;
    if (!l) {
        free(p);
        flow_free(f);
        return;
    }
    *p = (pcancel_t){a, l, f};
    a->pairing_busy = true;
    st_pair_session_cancel(f->session, pcancel_done, p);
}

static void pairing_restart(ctx_t *c, st_resp *out)
{
    if (!pairing_action(c, out)) return;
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
