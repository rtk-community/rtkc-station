/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Enregistrements : liste, téléchargement, contrôle, suppression. Inclus par st_api.c.
 *
 * Un disque peut ne plus répondre sans rendre d'erreur. Tout accès de la page au disque des enregistrements se fait donc
 * dans un fil, jamais dans la boucle, qui porte aussi la diffusion. Si ce fil n'avance plus pendant DISQUE_MUET_MS, la
 * page reçoit 503 ; tant qu'il reste bloqué, la même demande sur le même enregistrement est refusée tout de suite. */
#define DISQUE_MUET_MS 5000
#define DISQUE_FILS 4u /* en même temps ; les autres demandes attendent leur tour */
#define DISQUE_BLOC ((size_t)256 << 10)
#define DISQUE_PILE ((size_t)1 << 20)
#define CONTROLES_MAX 6u

struct st_disque {
    st_api *a;
    st_later *l;                  /* nullptr : client parti, ou réponse déjà faite */
    void (*travail)(st_disque *); /* dans le fil */
    void (*note)(st_disque *);    /* dans la boucle, une fois le travail fini, client parti ou non ; nullptr : rien */
    bool controle;                /* un seul à la fois : des dizaines de Mo en mémoire */
    bool efface;                  /* supprime des fichiers */
    bool campagne;                /* prévision demandée depuis Enregistrements */
    bool apercu, tete, complet;   /* purge : aperçu ; fichier : HEAD, quatre téléchargements déjà en cours */
    char *pipeline, *rel;
    size_t index;
    uint64_t n, octets;
    size_t jours;
    st_resp r;

    /* Changement de dossier RINEX. Le fil n'effectue aucune écriture. */
    st_preparation *preparation;
    bool permis, lot;
    st_change *reprises;
    size_t n_reprises;

    pthread_t th;
    atomic_bool actif;
    bool lance, muet;
    clockid_t horloge; /* temps de processeur du fil : s'il ne bouge plus, le disque ne répond plus */
    int64_t cpu, depuis;
    int tube[2];
    struct event *ev;

    /* Téléchargement, par blocs lus dans le fil. */
    bool creneau, rate;
    struct evhttp_request *req;
    struct evhttp_connection *con;
    uint64_t lu;
    uint8_t *bloc;
    size_t nb;
    st_disque *next;
};

/* ---- Fil ---- */
static void *disque_fil(void *arg)
{
    st_disque *j = arg;
    j->travail(j);
    ssize_t w;
    do w = write(j->tube[1], "x", 1);
    while (w < 0 && errno == EINTR);
    atomic_store(&j->actif, false);
    return nullptr;
}

static void disque_evt(evutil_socket_t fd, short what, void *arg);

static bool disque_lance(st_disque *j)
{
    if (!j->ev) {
        if (pipe(j->tube) != 0) return false;
        for (int k = 0; k < 2; k++) (void)fcntl(j->tube[k], F_SETFD, FD_CLOEXEC);
        j->ev = event_new(j->a->base, j->tube[0], EV_READ | EV_PERSIST, disque_evt, j);
    }
    if (!j->ev || event_add(j->ev, &(struct timeval){1, 0}) != 0) return false;
    pthread_attr_t at;
    if (pthread_attr_init(&at) != 0) return false;
    atomic_store(&j->actif, true);
    j->lance = pthread_attr_setstacksize(&at, DISQUE_PILE) == 0 && pthread_create(&j->th, &at, disque_fil, j) == 0;
    pthread_attr_destroy(&at);
    if (!j->lance) {
        atomic_store(&j->actif, false);
        event_del(j->ev);
        return false;
    }
    j->cpu = pthread_getcpuclockid(j->th, &j->horloge) == 0 ? -1 : -2;
    j->depuis = st_mono_ms();
    return true;
}

static void disque_annule_reglage(st_disque *j)
{
    if (!j->permis) return;
    st_settings_annuler(j->preparation);
    st_write_permit_release();
    j->permis = false;
}

static void disque_free(void *arg)
{
    st_disque *j = arg;
    if (j->creneau && j->a->downloads) j->a->downloads--;
    if (j->ev) event_free(j->ev);
    for (int k = 0; k < 2; k++)
        if (j->tube[k] >= 0) close(j->tube[k]);
    st_resp_free(&j->r);
    disque_annule_reglage(j);
    st_preparation_free(j->preparation);
    for (size_t i = 0; i < j->n_reprises; i++) st_change_free(&j->reprises[i]);
    free(j->reprises);
    free(j->bloc);
    free(j->pipeline);
    free(j->rel);
    free(j);
}

static void disque_retire(st_disque *j)
{
    for (st_disque **p = &j->a->disques; *p; p = &(*p)->next)
        if (*p == j) {
            *p = j->next;
            return;
        }
}

/* ---- Boucle ---- */
static void disque_repond(st_disque *j, st_resp *r)
{
    disque_annule_reglage(j);
    st_later *l = j->l;
    j->l = nullptr;
    st_later_reply(l, r);
}

static void disque_refus(st_disque *j)
{
    st_resp r = {0};
    err(&r, 503, "disk_silent",
        j->efface && j->lance ? "le disque des enregistrements ne répond plus : la suppression demandée peut encore se faire à son retour"
                              : "le disque des enregistrements ne répond plus", true);
    disque_repond(j, &r);
}

static bool disque_meme(const st_disque *a, const st_disque *b)
{
    return a->index == b->index && !strcmp(a->pipeline, b->pipeline);
}

/* Lance ce qui attend. */
static void disque_suivants(st_api *a)
{
    size_t n = 0;
    bool controle = false;
    for (const st_disque *j = a->disques; j; j = j->next)
        if (j->lance && !j->muet) {
            n += !j->controle;
            controle = controle || j->controle;
        }
    for (st_disque *j = a->disques, *s; j; j = s) {
        s = j->next;
        if (j->lance || !j->l || (j->controle ? controle : n >= DISQUE_FILS)) continue;
        if (disque_lance(j)) {
            n += !j->controle;
            controle = controle || j->controle;
            continue;
        }
        disque_retire(j);
        err(&j->r, 500, "internal", j->controle ? "contrôle interrompu" : "mémoire épuisée", true);
        disque_repond(j, &j->r);
        disque_free(j);
    }
}

static void fichier_fermer(st_disque *j)
{
    close(j->r.fd_plus1 - 1);
    j->r.fd_plus1 = 0;
}

/* Plus rien à répondre. Même fermer un fichier peut attendre le disque : dans le fil aussi. */
static void disque_quitter(st_disque *j)
{
    st_api *a = j->a;
    if (j->r.fd_plus1 && a->http) {
        j->travail = fichier_fermer;
        if (disque_lance(j)) return;
    }
    disque_retire(j);
    disque_free(j);
    disque_suivants(a);
}

static void envoi_parti(struct evhttp_connection *con, void *arg)
{
    (void)con;
    st_disque *j = arg;
    /* Client parti pendant l'envoi : libevent détache la demande de la connexion et nous la laisse. */
    if (j->req && !evhttp_request_get_connection(j->req)) evhttp_request_free(j->req);
    j->con = nullptr;
    j->req = nullptr;
    if (!j->lance) disque_quitter(j);
}

static void fichier_bloc(st_disque *j)
{
    j->nb = 0;
    const uint64_t reste = j->r.fd_len - j->lu;
    const size_t veut = reste < DISQUE_BLOC ? (size_t)reste : DISQUE_BLOC;
    if (!j->bloc) j->bloc = malloc(DISQUE_BLOC);
    while (j->bloc && j->nb < veut) {
        ssize_t k = pread(j->r.fd_plus1 - 1, j->bloc + j->nb, veut - j->nb, (off_t)(j->lu + j->nb));
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) break;
        j->nb += (size_t)k;
    }
    j->rate = !j->bloc || j->nb < veut;
    j->lu += j->nb;
    if (j->lu == j->r.fd_len) fichier_fermer(j);
}

/* Bloc parti : le suivant, ou la fin. */
static void envoi_suite(struct evhttp_connection *con, void *arg)
{
    st_disque *j = arg;
    if (j->r.fd_plus1) {
        j->travail = fichier_bloc;
        if (!disque_lance(j)) evhttp_connection_free(con); /* envoi_parti */
        return;
    }
    struct evhttp_request *req = j->req;
    st_cnx_fermeture(con, nullptr, nullptr);
    j->con = nullptr;
    j->req = nullptr;
    evhttp_send_reply_end(req);
    disque_quitter(j);
}

static void envoi_debut(st_disque *j)
{
    st_later *l = j->l;
    j->l = nullptr;
    j->req = l->req;
    j->con = l->con;
    if (l->watch) event_free(l->watch);
    free(l);
    struct evkeyvalq *oh = evhttp_request_get_output_headers(j->req);
    for (size_t i = 0; i < j->r.nh; i++) evhttp_add_header(oh, j->r.h[i].name, j->r.h[i].value);
    st_cnx_fermeture(j->con, envoi_parti, j);
    evhttp_send_reply_start(j->req, j->r.status, st_http_reason(j->r.status));
    envoi_suite(j->con, j);
}

static void envoi_bloc(st_disque *j)
{
    struct evbuffer *b = j->rate ? nullptr : evbuffer_new();
    if (!b || (j->nb && evbuffer_add(b, j->bloc, j->nb) != 0)) {
        if (b) evbuffer_free(b);
        evhttp_connection_free(j->con); /* envoi_parti ; le client voit un fichier incomplet */
        return;
    }
    if (j->nb)
        evhttp_send_reply_chunk_with_cb(j->req, b, envoi_suite, j);
    else
        envoi_suite(j->con, j);
    evbuffer_free(b);
}

static void disque_silence(st_disque *j)
{
    struct timespec t;
    const int64_t mono = st_mono_ms();
    if (j->muet || j->cpu == -2 || clock_gettime(j->horloge, &t) != 0) return;
    const int64_t cpu = (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
    if (cpu != j->cpu) {
        j->cpu = cpu;
        j->depuis = mono;
    }
    if (mono - j->depuis < DISQUE_MUET_MS) return;
    st_api *a = j->a;
    j->muet = true;
    if (j->creneau) a->downloads--;
    j->creneau = false;
    if (j->con)
        evhttp_connection_free(j->con);
    else if (j->l)
        disque_refus(j);
    for (st_disque *q = a->disques, *s; q; q = s) {
        s = q->next;
        if (q->lance || !q->l || !disque_meme(q, j)) continue;
        disque_retire(q);
        disque_refus(q);
        disque_free(q);
    }
    disque_suivants(a);
}

static void disque_evt(evutil_socket_t fd, short what, void *arg)
{
    st_disque *j = arg;
    char x;
    if (!(what & EV_READ)) {
        disque_silence(j);
        return;
    }
    (void)!read((int)fd, &x, 1);
    event_del(j->ev);
    pthread_join(j->th, nullptr);
    j->lance = j->muet = false;
    if (j->note) j->note(j);
    j->note = nullptr;
    st_api *a = j->a;
    if (j->con) {
        envoi_bloc(j);
    } else if (j->l && j->r.fd_plus1) {
        envoi_debut(j);
    } else {
        if (j->l) disque_repond(j, &j->r);
        disque_quitter(j);
    }
    disque_suivants(a);
}

static void disque_parti(void *arg)
{
    st_disque *j = arg;
    st_resp r = {0};
    disque_repond(j, &r);
    if (j->lance) return; /* le fil finit, son résultat est jeté */
    disque_retire(j);
    disque_free(j);
}

static void disque_later(st_later *l, void *arg)
{
    st_disque *j = arg, **p = &j->a->disques;
    size_t n = 0;
    j->l = l;
    for (; *p; p = &(*p)->next) {
        if ((*p)->muet && disque_meme(*p, j)) {
            disque_refus(j);
            disque_free(j);
            return;
        }
        n += (*p)->controle && !(*p)->muet;
    }
    if (j->controle && n >= CONTROLES_MAX) {
        err(&j->r, 429, "check_busy", "des contrôles de fichiers sont déjà en attente : réessayez après leur fin", true);
        disque_repond(j, &j->r);
        disque_free(j);
        return;
    }
    *p = j;
    st_later_on_gone(l, disque_parti, j);
    disque_suivants(j->a);
}

/* Réponse faite plus tard par `travail`. nullptr : mémoire épuisée, déjà dit. */
static st_disque *disque_demande(ctx_t *c, st_resp *out, void (*travail)(st_disque *))
{
    st_disque *j = calloc(1, sizeof *j);
    if (j) *j = (st_disque){.a = c->a, .travail = travail, .tube = {-1, -1}, .pipeline = st_strdup("")};
    if (!j || !j->pipeline) {
        free(j);
        err(out, 500, "internal", "mémoire épuisée", true);
        return nullptr;
    }
    out->later = disque_later;
    out->later_arg = j;
    out->later_free = disque_free;
    return j;
}

/* Un fil est-il encore retenu par un disque ? Un calcul qui avance est attendu, 20 s au plus ; une seconde sans
 * avancer : le disque ne répond plus. */
bool st_api_bloquee(const st_api *a)
{
    int64_t avant = -1;
    for (int k = 0, fige = 0; a && k < 2000 && fige < 100; k++) {
        bool actif = false;
        int64_t cpu = 0;
        for (const st_disque *j = a->disques; j; j = j->next) {
            if (!atomic_load(&j->actif)) continue;
            struct timespec t;
            actif = true;
            if (j->cpu != -2 && clock_gettime(j->horloge, &t) == 0) cpu += (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
        }
        if (!actif) return false;
        fige = cpu == avant ? fige + 1 : 0;
        avant = cpu;
        nanosleep(&(struct timespec){0, 10000000}, nullptr);
    }
    return a != nullptr;
}

static void disques_free(st_api *a)
{
    while (a->disques) {
        st_disque *j = a->disques;
        a->disques = j->next;
        if (j->lance) pthread_join(j->th, nullptr);
        disque_free(j);
    }
}

/* ---- Routes ---- */
static void liste_travail(st_disque *j)
{
    int64_t now = j->campagne ? st_now_ms() : 0;
    sj *v = j->campagne ? st_records_campagne(j->a->cfg, j->a->dir, now) : st_records_list(j->a->cfg, j->a->dir);
    if (!v || (j->campagne && !st_vigie_campagne(v, st_shared_place(j->a->shared), j->a->dir, now))) {
        sj_free(v);
        err(&j->r, 500, "list_failed", "liste des archives indisponible", true);
        return;
    }
    json_resp(&j->r, 200, v);
    hdr(&j->r, "cache-control", "no-store");
}

static void records_list(ctx_t *c, st_resp *out)
{
    st_disque *j = disque_demande(c, out, liste_travail);
    if (!j) return;
    char *val = query_get(c->r->query, "campaign");
    j->campagne = val && !strcmp(val, "1");
    j->controle = j->campagne; /* la prévision lit les journaux en mémoire : une à la fois */
    free(val);
}

/* Les erreurs système de st_records portent le texte de strerror seul : on y ajoute « (os error
 * N) » comme l'affichage de std::io::Error (même texte, même numéro). */
static void rust_io_text(ge_ds *e)
{
    if (!e->s) return;
    for (int k = 1; k < 134; k++) {
        char t[256]; /* strerror_r (XSI) : aucun tampon alloué par la libc pour un code inconnu */
        if (strerror_r(k, t, sizeof t) != 0) continue;
        size_t n = strlen(t);
        if (e->len >= n && strcmp(e->s + e->len - n, t) == 0 && (e->len == n || e->s[e->len - n - 2] == ':')) {
            st_ds_printf(e, " (os error %d)", k);
            return;
        }
    }
}

/* Paramètres communs : pipeline, index (usize, sinon usize::MAX), path. */
static bool rec_query(const st_req *r, st_resp *out, char **pipeline, size_t *index, char **rel)
{
    *pipeline = query_get(r->query, "pipeline");
    if (!*pipeline) *pipeline = st_strdup("");
    char *i = query_get(r->query, "index");
    uint64_t v;
    *index = i && ge_parse_uint(ge_sv_cstr(i), SIZE_MAX, &v) ? (size_t)v : SIZE_MAX;
    free(i);
    *rel = query_get(r->query, "path");
    if (!*rel) *rel = st_strdup("");
    if (*pipeline && *rel && strchr(*rel, '/')) return true;
    err(out, 400, "bad_path", "chemin AAAAMMJJ/fichier attendu", false);
    free(*pipeline);
    free(*rel);
    return false;
}

/* Réponse faite plus tard par `travail`, sur un jour ou un fichier (pris). */
static st_disque *disque_demande_de(ctx_t *c, st_resp *out, void (*travail)(st_disque *), char *pipeline, size_t index,
                                    char *rel)
{
    st_disque *j = disque_demande(c, out, travail);
    if (!j) {
        free(pipeline);
        free(rel);
        return nullptr;
    }
    free(j->pipeline);
    j->pipeline = pipeline;
    j->index = index;
    j->rel = rel;
    return j;
}

/* Dans le fil. */
static bool trouve_fichier(st_disque *j, st_record *rec)
{
    ge_ds e = {0};
    *rec = (st_record){-1, nullptr};
    const bool ok = st_records_resolve(j->a->cfg, j->a->dir, j->pipeline, j->index, j->rel, rec, &e) == ST_REC_OK;
    if (!ok) {
        rust_io_text(&e);
        err(&j->r, 404, "not_found", e.s ? e.s : "", false);
    }
    ge_ds_free(&e);
    return ok;
}

static void fichier_travail(st_disque *j)
{
    st_resp *out = &j->r;
    st_record rec;
    if (!trouve_fichier(j, &rec)) return;
    int fd = -1;
    struct stat sb;
    if (j->complet) {
        err(out, 429, "download_busy", "quatre téléchargements déjà en cours : réessayez après leur fin", true);
    } else if ((fd = openat(rec.parent, rec.name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)) < 0) {
        ge_ds m = {0};
        io_error(&m, errno);
        err(out, 404, "not_found", m.s, false);
        ge_ds_free(&m);
    } else if (fstat(fd, &sb) != 0 || !S_ISREG(sb.st_mode)) {
        close(fd);
        err(out, 404, "not_found", "fichier d'enregistrement non ordinaire", false);
    } else {
        const char *base = strrchr(rec.name, '/');
        base = base ? base + 1 : rec.name;
        char len[32];
        snprintf(len, sizeof len, "%llu", (unsigned long long)sb.st_size);
        ge_ds disp = {0};
        st_ds_printf(&disp, "attachment; filename=\"%s\"", base);
        out->status = 200;
        hdr(out, "content-type", "application/octet-stream");
        hdr(out, "content-length", len);
        hdr(out, "content-disposition", disp.s ? disp.s : "");
        hdr(out, "cache-control", "no-store");
        ge_ds_free(&disp);
        out->fd_plus1 = fd + 1;
        out->fd_len = (uint64_t)sb.st_size;
        if (j->tete) fichier_fermer(j);
    }
    st_record_close(&rec);
}

static void records_file(ctx_t *c, st_resp *out)
{
    char *pipeline, *rel;
    size_t index;
    if (!rec_query(c->r, out, &pipeline, &index, &rel)) return;
    st_disque *j = disque_demande_de(c, out, fichier_travail, pipeline, index, rel);
    if (!j) return;
    j->tete = !strcmp(c->r->method, "HEAD");
    j->complet = c->a->downloads >= 4;
    j->creneau = !j->complet;
    c->a->downloads += j->creneau;
}

/* JSON de `ObsReport` (ordre des champs de la structure, comme `Json(rep)`). */
static void gs(ge_ds *d, const ge_string *s)
{
    sj *v = sj_strn(s->s ? s->s : "", s->len);
    sj_write(d, v);
    sj_free(v);
}

static void obs_report_json(ge_ds *d, const ge_obs_report *r)
{
    ge_ds_cat(d, "{\"version\":");
    gs(d, &r->version);
    ge_ds_cat(d, ",\"marker\":");
    gs(d, &r->marker);
    ge_ds_cat(d, ",\"receiver\":");
    gs(d, &r->receiver);
    ge_ds_cat(d, ",\"antenna\":");
    gs(d, &r->antenna);
    st_ds_printf(d, ",\"epochs\":%zu,\"first\":", r->epochs);
    if (r->has_first)
        gs(d, &r->first);
    else
        ge_ds_cat(d, "null");
    ge_ds_cat(d, ",\"last\":");
    if (r->has_last)
        gs(d, &r->last);
    else
        ge_ds_cat(d, "null");
    ge_ds_cat(d, ",\"interval_s\":");
    sj *f = r->has_interval ? sj_f64(r->interval_s) : sj_null();
    sj_write(d, f);
    sj_free(f);
    st_ds_printf(d, ",\"gaps\":%zu,\"missing_epochs\":%zu,\"systems\":[", r->gaps, r->missing_epochs);
    for (size_t i = 0; i < r->n_systems; i++) {
        if (i) ge_ds_ch(d, ',');
        ge_ds_ch(d, '"');
        ge_ds_cp(d, r->obs_types[i].sys);
        ge_ds_ch(d, '"');
    }
    ge_ds_cat(d, "],\"obs_types\":{");
    for (size_t i = 0; i < r->n_systems; i++) {
        if (i) ge_ds_ch(d, ',');
        ge_ds_ch(d, '"');
        ge_ds_cp(d, r->obs_types[i].sys);
        ge_ds_cat(d, "\":[");
        for (size_t j = 0; j < r->obs_types[i].n_types; j++) {
            if (j) ge_ds_ch(d, ',');
            gs(d, &r->obs_types[i].types[j]);
        }
        ge_ds_ch(d, ']');
    }
    st_ds_printf(d, "},\"errors\":%zu,\"warnings\":%zu,\"findings\":[", r->errors, r->warnings);
    for (size_t i = 0; i < r->n_findings; i++) {
        if (i) ge_ds_ch(d, ',');
        st_ds_printf(d, "{\"level\":\"%s\",\"line\":%zu,\"message\":",
                     r->findings[i].level == GE_LEVEL_ERROR ? "error" : "warning", r->findings[i].line);
        gs(d, &r->findings[i].message);
        ge_ds_ch(d, '}');
    }
    ge_ds_cat(d, "],\"sats\":[");
    for (size_t i = 0; i < r->n_sats; i++) {
        const ge_sat_report *s = &r->sats[i];
        if (i) ge_ds_ch(d, ',');
        ge_ds_cat(d, "{\"sat\":");
        gs(d, &s->sat);
        st_ds_printf(d, ",\"epochs\":%zu,\"presence\":", s->epochs);
        sj *p = sj_f64(s->presence);
        sj_write(d, p);
        sj_free(p);
        ge_ds_cat(d, ",\"obs\":{");
        for (size_t j = 0; j < s->n_obs; j++) {
            if (j) ge_ds_ch(d, ',');
            gs(d, &s->obs[j].type);
            st_ds_printf(d, ":%zu", s->obs[j].count);
        }
        st_ds_printf(d, "},\"slips\":%zu}", s->slips);
    }
    st_ds_printf(d, "],\"conform\":%s}", r->conform ? "true" : "false");
}

/* Contrôle d'un fichier RINEX : il peut prendre plus d'une seconde. */
static void controle_travail(st_disque *j)
{
    st_resp *out = &j->r;
    st_record rec;
    if (!trouve_fichier(j, &rec)) return;
    ge_ds text = {0}, e = {0};
    ge_obs_report rep = {0};
    if (st_records_check_text(rec.parent, rec.name, &text, &e) != ST_REC_OK) {
        rust_io_text(&e);
        err(out, 422, "unreadable", e.s ? e.s : "", false);
    } else if (st_rinex_controle(rec.name, text.s ? text.s : "", text.len, &rep) != GC_OK) {
        err(out, 500, "internal", "contrôle interrompu", false);
    } else {
        out->status = 200;
        hdr(out, "content-type", "application/json");
        obs_report_json(&out->body, &rep);
        hdr(out, "cache-control", "no-store");
        ge_obs_report_free(&rep);
    }
    ge_ds_free(&text);
    ge_ds_free(&e);
    st_record_close(&rec);
}

static void records_check(ctx_t *c, st_resp *out)
{
    char *pipeline, *rel;
    size_t index;
    if (!rec_query(c->r, out, &pipeline, &index, &rel)) return;
    if (!strstr(rel, "_MO.")) {
        err(out, 400, "not_observation", "contrôle prévu pour les fichiers d'observations (…_MO.rnx)", false);
        free(pipeline);
        free(rel);
        return;
    }
    st_disque *j = disque_demande_de(c, out, controle_travail, pipeline, index, rel);
    if (j) j->controle = true;
}

static void supprime_travail(st_disque *j)
{
    st_resp *out = &j->r;
    st_record rec;
    if (!trouve_fichier(j, &rec)) return;
    ge_ds e = {0};
    uint64_t freed = 0;
    if (st_records_in_progress(j->rel, st_now_ms() / 1000)) {
        err(out, 409, "recording_in_progress",
            "enregistrement en cours : le jour (UTC) et le fichier en cours d'écriture ne se suppriment pas", false);
    } else if (st_records_delete(rec.parent, rec.name, &freed, &e) != ST_REC_OK) {
        rust_io_text(&e);
        err(out, 409, "delete_failed", e.s ? e.s : "", false);
    } else {
        fprintf(stderr, "enregistrement supprimé depuis la page : chaîne %s, %s (%llu octets)\n", j->pipeline, j->rel,
                (unsigned long long)freed);
        sj *o = sj_obj();
        if (o && sj_set(o, "deleted", sj_str(j->rel)) && sj_set(o, "bytes", sj_u64(freed)))
            json_resp(out, 200, o);
        else
            sj_free(o);
    }
    st_record_close(&rec);
    ge_ds_free(&e);
}

static void records_delete(ctx_t *c, st_resp *out)
{
    static const sf_field F[] = {{"pipeline", SF_STRING, false}, {"index", SF_USIZE, false}, {"path", SF_STRING, false}};
    sf_value b[3];
    if (!json_extract(c->r, "RecordsDelete", F, 3, b, out)) return;
    if (!need_login(c, out)) {
        char *p = st_strndup(b[0].s, b[0].sn), *r = st_strndup(b[2].s, b[2].sn);
        if (p && r) {
            st_disque *j = disque_demande_de(c, out, supprime_travail, p, (size_t)b[1].u, r);
            if (j) j->efface = true;
        } else {
            free(p);
            free(r);
            err(out, 500, "internal", "mémoire épuisée", false);
        }
    }
    st_serde_values_free(b, 3);
}
