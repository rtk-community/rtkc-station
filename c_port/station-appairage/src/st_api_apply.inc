/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Routes d'écriture de l'API (lot A, tranche 2, appairage) : `POST /api/settings/apply`,
 * `/api/advice/apply`, `/api/correction/apply`, réponses différées (appels au hub), sortie 76
 * après 2 s (`lifecycle::exit`). Inclus par station-reseau/src/st_api.c (types et aides privés
 * de l'API). */

/* ---- Réponses différées ------------------------------------------------------------------ */
/* Commune aux deux formes de réponse différée : `later_new` (appairage, appels au hub) et
 * `st_resp.later` / `st_later_reply` (points 4 et 5, station-reseau/src/st_api.c). */
struct st_later {
    bool visiteur; /* demande sans session (st_resp) */
    st_api *a;
    struct evhttp_request *req; /* st_later_reply : nullptr si la connexion est fermée entre-temps */
    struct evhttp_connection *con;
    bool head, attached, gone, has_ready;
    st_resp ready;
    /* `st_later_on_gone` (point 5, mise à jour manuelle) : rappel de coupure, surveillance de la
     * socket (evhttp ne lit plus la connexion avant la réponse). */
    void (*gone_fn)(void *arg);
    void *gone_arg;
    struct event *watch;
};

static void send_resp(st_api *a, struct evhttp_request *req, st_resp *out);

static st_later *later_new(ctx_t *c, st_resp *out)
{
    st_later *l = calloc(1, sizeof *l);
    if (!l) {
        err(out, 500, "internal", "mémoire épuisée", true);
        return nullptr;
    }
    l->a = c->a;
    l->head = strcmp(c->r->method, "HEAD") == 0;
    out->deferred = l;
    c->a->deferred++;
    return l;
}

static void later_conn_closed(struct evhttp_connection *con, void *arg)
{
    (void)con;
    st_later *l = arg;
    l->gone = true;
}

/* Réponse d'une route différée : envoyée (ou gardée jusqu'au retour de la route). r est pris. */
static void later_finish(st_later *l, st_resp *r)
{
    if (!l->attached) {
        l->ready = *r;
        l->has_ready = true;
        return;
    }
    st_api *a = l->a;
    if (!l->gone && l->req) {
        struct evhttp_connection *con = evhttp_request_get_connection(l->req);
        if (con) st_cnx_fermeture(con, nullptr, nullptr);
        send_resp(a, l->req, r);
    }
    st_resp_free(r);
    if (a->deferred) a->deferred--;
    free(l);
}

static void later_attach(st_later *l, struct evhttp_request *req)
{
    if (l->has_ready) {
        st_api *a = l->a;
        send_resp(a, req, &l->ready);
        st_resp_free(&l->ready);
        if (a->deferred) a->deferred--;
        free(l);
        return;
    }
    l->req = req;
    l->attached = true;
    struct evhttp_connection *con = evhttp_request_get_connection(req);
    if (con) st_cnx_fermeture(con, later_conn_closed, l);
}

/* ---- Sortie 76 dans 2 s (`tokio::spawn(sleep(2 s) ; lifecycle::exit(76, cause))`) ---------- */
static void exit_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_api *a = arg;
    if (a->exit_fn) a->exit_fn(a->exit_arg, ST_EXIT_RESTART, a->restart_cause);
}

static void restart_later(st_api *a, const char *cause)
{
    if (!a->base) return;
    if (!a->restart_ev) a->restart_ev = evtimer_new(a->base, exit_cb, a);
    if (!a->restart_ev || evtimer_pending(a->restart_ev, nullptr)) return; /* déjà demandée : elle garde son heure */
    a->restart_cause = cause;
    struct timeval tv = {2, 0};
    (void)evtimer_add(a->restart_ev, &tv);
}

void st_api_set_exit(st_api *a, st_api_exit_fn fn, void *arg)
{
    a->exit_fn = fn;
    a->exit_arg = arg;
}

/* ---- Corps JSON d'une structure à champs composés ----------------------------------------- */
/* Content-Type, puis lecture (syntaxe et forme d'objet par st_serde, comme axum) ; vrai et la
 * valeur lue, sinon la réponse de refus dans out. */
static bool json_value(ctx_t *c, const char *name, const sf_field *f, size_t nf, sf_value *vals, sj **v,
                       st_resp *out)
{
    *v = nullptr;
    if (!json_content_type(c->r)) {
        text_resp(out, 415, "Expected request with `Content-Type: application/json`");
        return false;
    }
    ge_ds m = {0};
    int st = st_serde_struct(c->r->body, c->r->body_n, name, f, nf, vals, &m);
    if (st != 0) {
        if (st < 0)
            err(out, 500, "internal", "mémoire épuisée", true);
        else
            text_resp(out, st, m.s ? m.s : "");
        ge_ds_free(&m);
        return false;
    }
    ge_ds_free(&m);
    *v = sj_parse(c->r->body, c->r->body_n);
    if (!*v) {
        st_serde_values_free(vals, nf);
        err(out, 500, "internal", "mémoire épuisée", true);
        return false;
    }
    return true;
}

/* Refus 422 d'un champ composé (texte de serde non reproduit : écart du README). */
static void data_refused(st_resp *out, const char *what)
{
    ge_ds m = {0};
    st_ds_printf(&m, "Failed to deserialize the JSON body into the target type: %s", what);
    text_resp(out, 422, m.s ? m.s : "");
    ge_ds_free(&m);
}

static const char *base_of(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static st_mode edition_mode_of(const st_api *a) { return st_edition_mode(a->edition == ST_EDITION_MASTER); }

/* Même garde pour un changement seul et pour l'enregistrement groupé.
 * La présence de [api] user ne garantit pas qu'un mot de passe ait été choisi. */
static bool lecture_refusee(const st_api *a, st_resp *out, const st_change *ch)
{
    if (ch->op != ST_CH_UI_READ_PROTECT) return false;
    const st_fval *en = st_change_field(ch, "enabled");
    if (!en || !en->b || (st_login_configured(a->login) && !st_login_origine(a->login))) return false;
    err(out, 422, "password_required", "choisissez d'abord un mot de passe dans Système", false);
    return true;
}

static void reglages_fait(ctx_t *c, st_resp *out, const char *what, const char *backup, const char *cause,
                          const char *relance, bool vif);

/* ---- Enregistrement arrêté ou repris sans relance (propre au C) ----------------------------- */
/* Vrai si ces changements ne font qu'arrêter ou reprendre des enregistrements et que station.toml est bien
 * la configuration en service (un fichier retouché à la main attend une relance) : à voir avant d'écrire. */
static bool sans_relance(const st_api *a, const st_change *cs, size_t n)
{
    if (!a->recording || !n) return false;
    for (size_t i = 0; i < n; i++) {
        if (cs[i].op != ST_CH_OUTPUT_ENABLE) return false;
        const st_fval *p = st_change_field(&cs[i], "pipeline"), *x = st_change_field(&cs[i], "index");
        const st_pipeline *q = nullptr;
        for (size_t k = 0; p && p->s && k < a->cfg->n_pipelines && !q; k++)
            if (!strcmp(a->cfg->pipelines[k].id, p->s)) q = &a->cfg->pipelines[k];
        if (!q || !x || x->u >= q->n_outputs) return false;
        st_output_kind kind = q->outputs[x->u].kind;
        if (kind != ST_OUT_RINEX && kind != ST_OUT_FILE) return false;
    }
    size_t len = 0;
    char *text = st_read_small(a->config_path, 64u << 20, &len), ici[65], la[65];
    st_config cfg;
    bool ok = text && ge_utf8_valid(text, len) && st_config_parse(text, len, &cfg);
    free(text);
    if (!ok) return false;
    ok = st_config_fingerprint(&cfg, la) && st_config_fingerprint(a->cfg, ici) && !strcmp(ici, la);
    st_config_free(&cfg);
    return ok;
}

/* station.toml écrit : les enregistrements suivent, tout le reste continue. Faux : relance à faire. */
static bool appliquer_enregistrements(const st_api *a, const st_change *cs, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (!a->recording(a->recording_set_arg, st_change_field(&cs[i], "pipeline")->s,
                          (size_t)st_change_field(&cs[i], "index")->u, st_change_field(&cs[i], "enabled")->b))
            return false;
    return true;
}

/* ---- POST /api/settings/apply --------------------------------------------------------------- */
static void reglage_refuse(st_resp *out, int r, const ge_ds *e)
{
    const char *m = r == -2 ? "mémoire épuisée" : e->s ? e->s : "";
    if (r == ST_SETTINGS_SESSION)
        err(out, 401, "session_required", m, false);
    else
        err(out, 422, "settings_refused", m, false);
}

static void settings_apply(ctx_t *c, st_resp *out)
{
    sj *v;
    sf_value none[1];
    if (!json_value(c, "SettingsRequest", nullptr, 0, none, &v, out)) return;
    const sj *chv = sj_get(v, "change");
    st_change ch;
    if (!chv) {
        data_refused(out, "missing field `change`");
        sj_free(v);
        return;
    }
    if (!st_change_from_json(chv, &ch)) {
        data_refused(out, "change: invalid value");
        sj_free(v);
        return;
    }
    sj_free(v);
    st_api *a = c->a;
    if ((reglage_protege(c, &ch) ? need_session(c, out) : need_login(c, out)) || lecture_refusee(a, out, &ch)) goto out;
    if (st_sd_maint_busy(a->sd)) {
        err(out, 409, "maintenance_busy", "réglage du récepteur en cours, réessayez dans un instant", true);
        goto out;
    }
    if (ch.op == ST_CH_MODEL) {
        const st_fval *m = st_change_field(&ch, "model");
        if (m && m->s && strcmp(m->s, "ssr") == 0) {
            st_cap_inputs mi;
            st_cap_verdict vd;
            bool allowed = false;
            if (st_cap_machine(&mi)) {
                if (st_cap_evaluate(&mi, &vd)) {
                    allowed = vd.ssr_allowed;
                    st_cap_verdict_free(&vd);
                }
                st_cap_inputs_free(&mi);
            }
            if (!allowed) {
                ge_ds t = {0};
                st_ds_printf(&t,
                             "machine trop juste pour le mode base SSR : %u Mo de mémoire au moins (Orange Pi Zero 3 "
                             "ou Raspberry Pi 4 conseillé)",
                             (unsigned)ST_MULTI_MIN_MB);
                err(out, 422, "machine_too_small", t.s ? t.s : "", false);
                ge_ds_free(&t);
                goto out;
            }
        }
    }
    if (ch.op == ST_CH_UI_PASSWORD_SET && !st_mode_herite() && sans_mot_de_passe(a)) {
        err(out, 409, "login_setup_required", "aucun mot de passe n'est encore choisi : créez-le d'abord", false);
        goto out;
    }
    if (ch.op == ST_CH_UI_PASSWORD_SET) {
        const st_fval *pw = st_change_field(&ch, "password"), *cur = st_change_field(&ch, "current");
        uint64_t now = st_mono_ns(), wait;
        ge_ds k = {0};
        st_ds_printf(&k, "ip:%s", c->r->peer_ip);
        bool locked = st_per_address_locked(&a->per_address, k.s ? k.s : "", now, &wait);
        ge_ds_free(&k);
        if (locked) {
            err(out, 429, "login_locked", "trop d'essais : réessayez plus tard", true);
        } else if (st_login_check(a->login, cur && cur->s ? cur->s : "", cur && cur->s ? strlen(cur->s) : 0) !=
                   ST_VERDICT_OK) {
            login_failed(a, c->r->peer_ip);
            err(out, 403, "current_password_refused", "mot de passe actuel incorrect", false);
        } else {
            st_oubli_cancel(&a->oubli);
            ge_ds line = {0}, e = {0};
            const char *p = pw && pw->s ? pw->s : "";
            if (st_login_change(a->login, p, strlen(p), &line, &e)) {
                char fp[65];
                st_sess_fingerprint(line.s, fp);
                size_t n = st_sessions_rekey(&a->sessions, fp);
                fprintf(stderr, "connexion : mot de passe changé, %zu appareil(s) déconnecté(s)\n", n);
                open_session(c, out);
            } else {
                err(out, 422, "settings_refused", e.s ? e.s : "", false);
            }
            if (line.s) OPENSSL_cleanse(line.s, line.len);
            ge_ds_free(&line);
            ge_ds_free(&e);
        }
        goto out;
    }
    if (!write_permit(out, "restart_pending",
                      "un changement vient d'être enregistré : la station redémarre, rechargez la page"))
        goto out;
    bool vif = sans_relance(a, &ch, 1);
    ge_ds backup = {0}, what = {0}, e = {0};
    int r = st_settings_rewrite(a->config_path, edition_mode_of(a), &ch, &backup, &what, &e);
    if (r) {
        st_write_permit_release();
        reglage_refuse(out, r, &e);
    } else {
        reglages_fait(c, out, what.s ? what.s : "", backup.s ? backup.s : "", "réglage appliqué",
                      "changement de réglage", vif && appliquer_enregistrements(a, &ch, 1));
    }
    ge_ds_free(&backup);
    ge_ds_free(&what);
    ge_ds_free(&e);
out:
    st_change_free(&ch);
}

/* ---- Liaison au hub d'une chaîne ------------------------------------------------------------ */
/* `a.full.hub.iter().find(h.pipeline == pid || (h.pipeline absent && première chaîne == pid))`. */
static const st_hub_config *hub_of(const st_config *cfg, const char *pid)
{
    const char *first = cfg->n_pipelines ? cfg->pipelines[0].id : nullptr;
    for (size_t i = 0; i < cfg->n_hub; i++) {
        const st_hub_config *h = &cfg->hub[i];
        if ((h->pipeline && strcmp(h->pipeline, pid) == 0) || (!h->pipeline && first && strcmp(first, pid) == 0))
            return h;
    }
    return nullptr;
}

static const st_pipeline *pipe_of(const st_config *cfg, const char *pid)
{
    for (size_t i = 0; i < cfg->n_pipelines; i++)
        if (strcmp(cfg->pipelines[i].id, pid) == 0) return &cfg->pipelines[i];
    return nullptr;
}

/* `CallError` en texte (`Display`). */
static void call_err_text(ge_ds *d, const st_call_error *e) { st_call_error_text(d, e); }

/* ---- POST /api/advice/apply ----------------------------------------------------------------- */
typedef struct {
    st_api *a;
    st_later *l;
    st_hub_client *client;
    char *pid, *finding;
    st_patch patch;
} advice_t;

static void advice_free(advice_t *x)
{
    st_hub_client_free(x->client);
    free(x->pid);
    free(x->finding);
    st_patch_free(&x->patch);
    free(x);
}

static void advice_got(void *arg, int status, sj *adv, st_call_error *e)
{
    advice_t *x = arg;
    st_resp out = {0};
    st_api *a = x->a;
    if (status == -2 && !e) {
        err(&out, 502, "hub_unreachable", "conseils illisibles : arrêt", true);
    } else if (e) {
        ge_ds t = {0}, m = {0};
        call_err_text(&t, e);
        st_ds_printf(&m, "conseils illisibles : %s", t.s ? t.s : "");
        err(&out, 502, "hub_unreachable", m.s ? m.s : "", e->retryable);
        ge_ds_free(&t);
        ge_ds_free(&m);
        st_call_error_free(e);
        free(e);
        st_write_permit_release();
    } else {
        st_patch found;
        bool has = st_advice_find_patch(adv, x->finding, &found);
        bool same = false;
        if (has) {
            sj *p1 = st_patch_to_json(&found), *p2 = st_patch_to_json(&x->patch);
            same = p1 && p2 && sj_eq(p1, p2);
            sj_free(p1);
            sj_free(p2);
            st_patch_free(&found);
        }
        if (!has) {
            st_write_permit_release();
            err(&out, 409, "advice_gone", "le hub ne fait plus ce constat (ou ne propose pas de réglage) : rien n'est changé",
                false);
        } else if (!same) {
            st_write_permit_release();
            err(&out, 409, "patch_mismatch", "le hub propose maintenant un autre réglage : rechargez la page", false);
        } else {
            const char *mp;
            size_t mn;
            const sj *mv = sj_get(adv, "mountpoint");
            char *mount = mv && sj_as_str(mv, &mp, &mn) ? st_strndup(mp, mn) : st_strdup("");
            ge_ds backup = {0}, er = {0};
            int r = mount ? st_advice_rewrite_config(a->config_path, edition_mode_of(a), x->pid, mount, &x->patch,
                                                     &backup, &er)
                          : -2;
            if (r) {
                st_write_permit_release();
                err(&out, 409, "config_refused", r == -2 ? "mémoire épuisée" : er.s ? er.s : "", false);
            } else {
                ge_ds what = {0};
                st_patch_describe(&what, &x->patch, mount);
                st_advice_journal(a->dir, x->pid, x->finding, &x->patch, what.s ? what.s : "", backup.s ? backup.s : "");
                fprintf(stderr, "conseil du hub appliqué à la chaîne %s (%s) : %s ; copie %s ; relance dans 2 s\n", x->pid,
                        x->finding, what.s ? what.s : "", backup.s ? backup.s : "");
                restart_later(a, "conseil du hub appliqué");
                sj *o = sj_obj();
                if (o && sj_set(o, "applied", sj_bool(true)) && sj_set(o, "pipeline", sj_str(x->pid)) &&
                    sj_set(o, "finding", sj_str(x->finding)) && sj_set(o, "what", sj_str(what.s ? what.s : "")) &&
                    sj_set(o, "backup", sj_str(base_of(backup.s ? backup.s : ""))) &&
                    sj_set(o, "restart_in_s", sj_u64(2)))
                    json_resp(&out, 202, o);
                else {
                    sj_free(o);
                    err(&out, 500, "internal", "mémoire épuisée", true);
                }
                ge_ds_free(&what);
            }
            free(mount);
            ge_ds_free(&backup);
            ge_ds_free(&er);
        }
        sj_free(adv);
    }
    if (status == -2 && !e) st_write_permit_release();
    st_later *l = x->l;
    advice_free(x);
    later_finish(l, &out);
}

static void advice_apply(ctx_t *c, st_resp *out)
{
    static const sf_field F[] = {{"pipeline", SF_OPT_STRING, true}, {"finding", SF_STRING, false}};
    sf_value b[2];
    sj *v;
    /* champs connus : pipeline, finding, patch (deny_unknown_fields) */
    if (!json_value(c, "AdviceRequest", F, 2, b, &v, out)) return;
    st_patch patch = {0};
    bool unknown = false;
    for (size_t i = 0; v->kind == SJ_OBJ && i < v->o.n; i++) {
        const char *k = v->o.m[i].k;
        if (strcmp(k, "pipeline") && strcmp(k, "finding") && strcmp(k, "patch")) unknown = true;
    }
    const sj *pv = sj_get(v, "patch");
    st_api *a = c->a;
    if (unknown) {
        data_refused(out, "unknown field, expected one of `pipeline`, `finding`, `patch`");
    } else if (!pv) {
        data_refused(out, "missing field `patch`");
    } else if (!st_patch_from_json(pv, &patch)) {
        data_refused(out, "patch: invalid value");
    } else if (!need_login(c, out)) {
        ge_ds e = {0};
        if (!write_permit(out, "restart_pending", "un changement est déjà en cours : rechargez la page")) {
            /* réponse déjà donnée */
        } else if (!st_patch_check(&patch, &e)) {
            st_write_permit_release();
            err(out, 400, "patch_refused", e.s ? e.s : "", false);
        } else {
            const char *pid = b[0].present && !b[0].is_null ? b[0].s : a->cfg->n_pipelines ? a->cfg->pipelines[0].id : "";
            const st_hub_config *h = nullptr;
            if (!pipe_of(a->cfg, pid)) {
                st_write_permit_release();
                ge_ds m = {0};
                st_ds_printf(&m, "chaîne %s inconnue", pid);
                err(out, 404, "pipeline_unknown", m.s ? m.s : "", false);
                ge_ds_free(&m);
            } else if (!(h = hub_of(a->cfg, pid))) {
                st_write_permit_release();
                err(out, 409, "no_hub", st_prov_texte("cette chaîne n'est pas reliée à un Hub de RTK Community", "cette chaîne n'est pas reliée à un RTKC Hub"), false);
            } else if (!a->base) {
                st_write_permit_release();
                err(out, 503, "unavailable", "boucle absente", true);
            } else {
                ge_ds ce = {0};
                st_hub_client *cl = st_hub_client_from_config(a->base, h, a->dir, &ce);
                if (!cl) {
                    st_write_permit_release();
                    err(out, 500, "hub_client", ce.s ? ce.s : "", false);
                } else {
                    advice_t *x = calloc(1, sizeof *x);
                    st_later *l = x ? later_new(c, out) : nullptr;
                    if (!x || !l) {
                        st_write_permit_release();
                        st_hub_client_free(cl);
                        free(x);
                        if (!l) err(out, 500, "internal", "mémoire épuisée", true);
                    } else {
                        *x = (advice_t){a, l, cl, st_strdup(pid), st_strndup(b[1].s, b[1].sn), patch};
                        patch = (st_patch){0};
                        if (st_hub_call(cl, "GET", "/api/v1/station/stream-advice", nullptr, nullptr, 0, 15, advice_got,
                                        x) != 0)
                            advice_got(x, -2, nullptr, nullptr);
                    }
                }
                ge_ds_free(&ce);
            }
        }
        ge_ds_free(&e);
    }
    st_patch_free(&patch);
    sj_free(v);
    st_serde_values_free(b, 2);
}

/* ---- POST /api/correction/apply ------------------------------------------------------------- */
typedef struct {
    st_api *a;
    st_later *l;
    st_hub_client *client;
    char *pid, *comment, *hub_url;
    double delta[3];
    const st_pipeline *pipe;
    sj *pc;
    int64_t fetched;
    st_snapshot snap;
    bool has_snap;
    st_ijournal journal;
    bool has_journal;
    st_intent intent;
    bool is_ecef;
    double nw[3];
    bool frame_checked; /* l'utilisateur confirme que les deux repères sont les mêmes */
    int64_t ref_gen;
    char *mountpoint;
} corr_t;

static void corr_free(corr_t *x)
{
    st_hub_client_free(x->client);
    free(x->pid);
    free(x->comment);
    free(x->hub_url);
    sj_free(x->pc);
    if (x->has_snap) st_snapshot_close(&x->snap);
    if (x->has_journal) st_ijournal_close(&x->journal);
    st_intent_free(&x->intent);
    free(x->mountpoint);
    free(x);
}

static void corr_end(corr_t *x, st_resp *out, bool release)
{
    if (release) st_write_permit_release();
    st_later *l = x->l;
    corr_free(x);
    later_finish(l, out);
}

static void corr_err(corr_t *x, int status, const char *code, const char *msg, bool retry)
{
    st_resp out = {0};
    err(&out, status, code, msg, retry);
    corr_end(x, &out, true);
}

static void rfc3339_millis_now(ge_ds *d)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm;
    time_t t = ts.tv_sec;
    gmtime_r(&t, &tm);
    st_ds_printf(d, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                 tm.tm_min, tm.tm_sec, (int)(ts.tv_nsec / 1000000));
}

static void corr_declared(void *arg, int rc, sj *decl, const char *e)
{
    corr_t *x = arg;
    st_api *a = x->a;
    if (rc) {
        if (rc == ST_DECLARE_REFUSED)
            corr_err(x, 409, "correction_refused", e, false);
        else
            corr_err(x, 502, "correction_pending", rc == -2 ? "mémoire épuisée" : e ? e : "", false);
        return;
    }
    ge_ds er = {0};
    if (!st_check_declaration(decl, x->mountpoint, x->ref_gen, &er)) {
        corr_err(x, 502, "hub_ack_invalid", er.s ? er.s : "", false);
    } else if (st_ijournal_acknowledge(&x->journal, decl, &er) != 0) {
        corr_err(x, 500, "correction_pending", er.s ? er.s : "", false);
    } else if (!st_check_observation_age(x->pc, st_now_ms(), &er)) {
        corr_err(x, 409, "hub_observation_stale", er.s ? er.s : "", false);
    } else {
        st_station_rewrite nw = x->pipe->station;
        if (x->is_ecef) {
            nw.has_ecef = true;
            memcpy(nw.ecef, x->nw, sizeof nw.ecef);
        } else {
            nw.has_llh = true;
            memcpy(nw.llh, x->nw, sizeof nw.llh);
        }
        ge_ds backup = {0};
        int r = st_correction_rewrite_snapshot(&x->snap, x->pid, &nw, &backup, &er);
        if (r) {
            ge_ds m = {0};
            st_ds_printf(&m, "déclaration faite au hub, écriture locale non confirmée : %s", er.s ? er.s : "");
            fprintf(stderr, "correction : %s\n", er.s ? er.s : "");
            corr_err(x, 500, "config_write", m.s ? m.s : "", false);
            ge_ds_free(&m);
        } else {
            ge_ds e2 = {0};
            if (st_ijournal_applied(&x->journal, &e2) != 0)
                fprintf(stderr, "correction appliquée, journal à réconcilier : %s\n", e2.s ? e2.s : "");
            ge_ds_free(&e2);
            st_correction_journal(a->dir, x->pid, x->delta, decl, backup.s ? backup.s : "");
            restart_later(a, "correction de la position appliquée");
            sj *o = sj_obj();
            int64_t id = 0, rg = 0;
            const sj *iv = sj_get(decl, "declaration_id"), *gv = sj_get(decl, "reference_generation");
            sj *d3 = sj_arr();
            bool ok = o && d3;
            for (int i = 0; ok && i < 3; i++) ok = sj_push(d3, sj_f64(x->delta[i]));
            ok = ok && sj_set(o, "applied", sj_bool(true)) && sj_set(o, "pipeline", sj_str(x->pid)) &&
                 sj_set(o, "delta_enu_m", d3);
            if (!ok && d3 && o && !sj_get(o, "delta_enu_m")) sj_free(d3);
            ok = ok && sj_set(o, "declaration_id", iv && sj_as_i64(iv, &id) ? sj_i64(id) : sj_null()) &&
                 sj_set(o, "reference_generation", gv && sj_as_i64(gv, &rg) ? sj_i64(rg) : sj_null()) &&
                 sj_set(o, "backup", sj_str(base_of(backup.s ? backup.s : ""))) && sj_set(o, "restart_in_s", sj_u64(2));
            st_resp out = {0};
            if (ok)
                json_resp(&out, 202, o);
            else {
                sj_free(o);
                err(&out, 500, "internal", "mémoire épuisée", true);
            }
            corr_end(x, &out, false);
        }
        ge_ds_free(&backup);
    }
    ge_ds_free(&er);
    sj_free(decl);
}

#include "station/st_hub_avis.h"
static void corr_got(void *arg, int status, sj *pc, st_call_error *e)
{
    corr_t *x = arg;
    st_api *a = x->a;
    if (status == -2 && !e) {
        corr_err(x, 502, "hub_unreachable", "contrôle de position illisible : arrêt", true);
        return;
    }
    if (e) {
        ge_ds t = {0}, m = {0};
        call_err_text(&t, e);
        st_ds_printf(&m, "contrôle de position illisible : %s", t.s ? t.s : "");
        bool retry = e->retryable;
        st_call_error_free(e);
        free(e);
        corr_err(x, 502, "hub_unreachable", m.s ? m.s : "", retry);
        ge_ds_free(&t);
        ge_ds_free(&m);
        return;
    }
    x->pc = pc;
    int64_t now = st_now_ms();
    ge_ds er = {0};
    bool has_ref, has_src;
    int64_t ref, src;
    const char *p;
    size_t n;
    if (!st_check_observation_age(pc, now, &er)) {
        corr_err(x, 409, "hub_observation_stale", er.s ? er.s : "", false);
        goto done;
    }
    if (!st_check_against_hub(pc, now, now, x->delta, &has_ref, &ref, &has_src, &src, &er)) {
        corr_err(x, 409, "delta_mismatch", er.s ? er.s : "", false);
        goto done;
    }
    if (!has_src || src < 0) {
        corr_err(x, 502, "hub_generation", "génération de source absente du contrôle de position", true);
        goto done;
    }
    if (!has_ref || ref < 0) {
        corr_err(x, 502, "hub_generation", "génération de référence absente ou invalide", false);
        goto done;
    }
    sj *log=st_read_journal(a->dir,ST_CORRECTION_JOURNAL,1024);
    sj *snap=st_shared_snapshot(a->shared,now);
    const sj *hubs=sj_get(snap,"hubs"),*gens=nullptr;
    for(size_t j=0;j<sj_len(hubs);j++){
        const sj *h=sj_at(hubs,j);
        if(!strcmp(st_avis_str(h,"pipeline"),x->pid)&&!strcmp(st_avis_str(h,"url"),x->hub_url))
            gens=sj_get(sj_get(sj_get(h,"resources"),"generations"),"body");
    }
    bool blocked=!log||st_avis_blocked(pc,log,x->pid,x->pipe->station.frame,gens,now);
    sj_free(log);sj_free(snap);
    if(blocked){
        if(st_avis_different_frame(pc,x->pipe->station.frame))
            corr_err(x,409,"frame_mismatch","Les repères du hub et de la Station sont différents.",false);
        else
            corr_err(x,409,"correction_pending","Attendez un nouveau contrôle du hub.",false);
        goto done;
    }
    if (!x->frame_checked && st_avis_frame_unknown(pc, x->pipe->station.frame)) {
        /* La page peut dater d'avant ce contrôle du hub : lui donner le repère pour qu'elle pose la question. */
        st_resp out = {0};
        sj *o = sj_obj();
        if (o && sj_set(o, "error", sj_str("Le hub et la Station n'indiquent pas clairement le même repère. "
                                           "Vérifiez que c'est le même, puis confirmez.")) &&
            sj_set(o, "code", sj_str("frame_unconfirmed")) && sj_set(o, "retryable", sj_bool(false)) &&
            sj_set(o, "retry_after_s", sj_null()) && sj_set(o, "request_id", sj_null()) &&
            sj_set(o, "hub_frame", sj_str(st_avis_hub_frame(pc)))) {
            json_resp(&out, 409, o);
        } else {
            sj_free(o);
            err(&out, 500, "internal", "mémoire épuisée", true);
        }
        corr_end(x, &out, true);
        goto done;
    }
    x->ref_gen = ref;
    if (!st_correction_shifted(&x->pipe->station, x->delta, &x->is_ecef, x->nw, &er)) {
        corr_err(x, 409, "no_declared_position", er.s ? er.s : "", false);
        goto done;
    }
    ge_ds comment = {0};
    if (x->comment) {
        ge_sv t = ge_sv_trim(ge_sv_cstr(x->comment));
        if (t.n) {
            ge_sv k = ge_sv_take_chars(t, 512);
            ge_ds_catn(&comment, k.p, k.n);
        }
    }
    if (!comment.len) {
        ge_ds f = {0};
        st_fmt_enu(&f, x->delta);
        st_ds_printf(&comment, "correction du hub appliquée par %s (%s)", st_prov_texte("Station de RTK Community", "RTKC Station"), f.s ? f.s : "");
        ge_ds_free(&f);
    }
    const sj *mv = sj_get(pc, "mountpoint");
    x->mountpoint = mv && sj_as_str(mv, &p, &n) ? st_strndup(p, n) : st_strdup("");
    ge_ds at = {0};
    rfc3339_millis_now(&at);
    sj *body = sj_obj();
    bool ok = body && x->mountpoint && sj_set(body, "mountpoint", sj_str(x->mountpoint)) &&
              sj_set(body, "effective_at_utc", sj_str(at.s ? at.s : "")) &&
              sj_set(body, "reason", sj_str("network_suggestion")) && sj_set(body, "comment", sj_str(comment.s ? comment.s : "")) &&
              sj_set(body, "expected_reference_generation", ref >= 0 ? sj_u64((uint64_t)ref) : sj_i64(ref));
    ge_ds_free(&at);
    ge_ds_free(&comment);
    if (!ok) {
        sj_free(body);
        corr_err(x, 500, "internal", "mémoire épuisée", true);
        goto done;
    }
    const sj *iv = sj_get(pc, "hub_instance_id");
    if (!(iv && sj_as_str(iv, &p, &n) && n > 0 && n <= 128)) {
        sj_free(body);
        corr_err(x, 502, "hub_identity", "identité de l’instance Hub absente", false);
        goto done;
    }
    char *instance = st_strndup(p, n);
    if (st_snapshot_open(&x->snap, a->config_path) != 0) {
        free(instance);
        sj_free(body);
        corr_err(x, 409, "config_read", "configuration illisible ou en cours de modification", false);
        goto done;
    }
    x->has_snap = true;
    /* position sur le disque : celle du démarrage ? */
    st_config disk;
    bool same = false;
    double e0[3];
    bool had = x->pipe->has_station && st_station_position_ecef(&x->pipe->station, e0);
    if (ge_utf8_valid(x->snap.text.s ? x->snap.text.s : "", x->snap.text.len) &&
        st_config_parse(x->snap.text.s ? x->snap.text.s : "", x->snap.text.len, &disk)) {
        const st_pipeline *dp = pipe_of(&disk, x->pid);
        double e1[3];
        bool has1 = dp && dp->has_station && st_station_position_ecef(&dp->station, e1);
        same = has1 == had && (!had || memcmp(e0, e1, sizeof e0) == 0);
        st_config_free(&disk);
    } else {
        same = !had;
    }
    if (!same) {
        free(instance);
        sj_free(body);
        corr_err(x, 409, "config_changed",
                 "position modifiée dans la configuration : rechargez Station avant toute correction", false);
        goto done;
    }
    if (st_ijournal_open(&x->journal, a->dir, x->pid, &er) != 0) {
        free(instance);
        sj_free(body);
        corr_err(x, 409, "correction_pending", er.s ? er.s : "", false);
        goto done;
    }
    x->has_journal = true;
    char key[37], sha[65];
    st_uuid_v4(key);
    st_digest_hex(x->snap.text.s ? x->snap.text.s : "", x->snap.text.len, sha);
    x->intent = (st_intent){.key = st_strdup(key), .pipeline = st_strdup(x->pid), .hub = st_strdup(x->hub_url),
                            .instance = instance, .mountpoint = st_strdup(x->mountpoint), .config_sha256 = st_strdup(sha),
                            .source_generation = src, .reference_generation = ref, .created_ms = now, .body = body};
    memcpy(x->intent.delta, x->delta, sizeof x->delta);
    st_ijournal_declare(&x->journal, x->client, &x->intent, now, nullptr, nullptr, corr_declared, x);
done:
    ge_ds_free(&er);
}

static void correction_apply(ctx_t *c, st_resp *out)
{
    static const sf_field F[] = {{"pipeline", SF_OPT_STRING, true}, {"comment", SF_OPT_STRING, true}};
    sf_value b[2];
    sj *v;
    if (!json_value(c, "ApplyRequest", F, 2, b, &v, out)) return;
    double d[3];
    const sj *dv = sj_get(v, "delta_enu_m");
    bool dok = dv && dv->kind == SJ_ARR && dv->a.n == 3;
    for (size_t i = 0; dok && i < 3; i++) dok = sj_as_f64(dv->a.v[i], &d[i]);
    st_api *a = c->a;
    if (!dv) {
        data_refused(out, "missing field `delta_enu_m`");
    } else if (!dok) {
        data_refused(out, "delta_enu_m: invalid value");
    } else if (!need_login(c, out)) {
        const char *pid = b[0].present && !b[0].is_null ? b[0].s : a->cfg->n_pipelines ? a->cfg->pipelines[0].id : "";
        const st_pipeline *pipe = nullptr;
        const st_hub_config *h = nullptr;
        double e0[3];
        if (!write_permit(out, "restart_pending", "un changement est déjà en cours : rechargez la page")) {
            /* réponse déjà donnée */
        } else if (!(pipe = pipe_of(a->cfg, pid))) {
            st_write_permit_release();
            ge_ds m = {0};
            st_ds_printf(&m, "chaîne %s inconnue", pid);
            err(out, 404, "pipeline_unknown", m.s ? m.s : "", false);
            ge_ds_free(&m);
        } else if (!(pipe->has_station && st_station_position_ecef(&pipe->station, e0))) {
            st_write_permit_release();
            err(out, 409, "no_declared_position",
                "cette chaîne ne déclare pas de coordonnée dans station.toml : c'est le récepteur qui émet la sienne, "
                "corrigez-la dans le récepteur",
                false);
        } else if (!(h = hub_of(a->cfg, pid))) {
            st_write_permit_release();
            err(out, 409, "no_hub", st_prov_texte("cette chaîne n'est pas reliée à un Hub de RTK Community", "cette chaîne n'est pas reliée à un RTKC Hub"), false);
        } else if (!a->base) {
            st_write_permit_release();
            err(out, 503, "unavailable", "boucle absente", true);
        } else {
            ge_ds ce = {0};
            st_hub_client *cl = st_hub_client_from_config(a->base, h, a->dir, &ce);
            if (!cl) {
                st_write_permit_release();
                err(out, 500, "hub_client", ce.s ? ce.s : "", false);
            } else {
                corr_t *x = calloc(1, sizeof *x);
                st_later *l = x ? later_new(c, out) : nullptr;
                if (!x || !l) {
                    st_write_permit_release();
                    st_hub_client_free(cl);
                    free(x);
                    if (!l) err(out, 500, "internal", "mémoire épuisée", true);
                } else {
                    x->a = a;
                    x->l = l;
                    x->client = cl;
                    x->pid = st_strdup(pid);
                    x->comment = b[1].present && !b[1].is_null ? st_strndup(b[1].s, b[1].sn) : nullptr;
                    size_t un = strlen(h->url);
                    while (un && h->url[un - 1] == '/') un--;
                    x->hub_url = st_strndup(h->url, un);
                    memcpy(x->delta, d, sizeof d);
                    x->frame_checked = sj_as_bool(sj_get(v, "frame_checked"), &x->frame_checked) && x->frame_checked;
                    x->pipe = pipe;
                    if (st_hub_call(cl, "GET", "/api/v1/station/position-check", nullptr, nullptr, 0, 15, corr_got, x) != 0)
                        corr_got(x, -2, nullptr, nullptr);
                }
            }
            ge_ds_free(&ce);
        }
    }
    sj_free(v);
    st_serde_values_free(b, 2);
}
