/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/notify.rs, envois (lot A, tranche 2) : file `Q`, `publish`,
 * `alert_event`, `run` (niveau, silence, canaux, journal, état), `send`, `send_mail`,
 * `send_reset_mail`, sur la boucle libevent. Voir st_notify.h ; ce qui part et quand : st_alertes.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_version.h"
#include "station/st_notify.h"
#include "station/st_alertes.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <event2/event.h>
#include <openssl/crypto.h>

#include "gnss_codec/gc_rs.h"
#include "station/st_files.h"
#include "station/st_hub_run.h"
#include "station/st_mail.h"
#include "station/st_netc.h"
#include "../../station/src/st_util.h"

#define QUEUE_MAX 100u /* envois d'essai en attente */
#define ETAT "secrets/alertes.etat"
#define ETAT_MAX (4u * 1024u * 1024u)
#define ETAT_FRAIS_MS (24u * 3600u * 1000u) /* état récrit une fois par jour, pour sa date */
#define JOURNAL_MAX (8u * 1024u * 1024u)
#define CORE_VERSION ST_VERSION

typedef struct {
    char *event, *key, *level, *message, *at_utc;
} note;

static void note_free(note *n)
{
    free(n->event);
    free(n->key);
    free(n->level);
    free(n->message);
    free(n->at_utc);
    *n = (note){0};
}

static st_note view(const note *n) { return (st_note){n->event, n->key, n->level, n->message, n->at_utc}; }

static struct {
    bool enabled;
    /* envois d'essai : un seul essai, sur tous les canaux, sans silence ni reprise */
    note items[QUEUE_MAX];
    size_t head, n;
    st_alertes *al;
    uint64_t sent, failed;
    sj *last_sent;
    char *last_error, *journal_error;
    /* tâche d'envoi */
    struct event_base *base;
    struct event *wake, *pause, *reveil;
    uint64_t ecrit; /* dernier enregistrement de l'état ; 0 : aucun */
    const st_notify_config *cfg;
    char *dir, *station;
    bool busy, dead, stopping;
    note cur;
    char **errs;
    size_t nerrs;
    int channel;
    unsigned canaux, rates; /* canaux de l'envoi en cours, ceux en échec */
    unsigned joints;        /* en échec, mais le serveur a pu prendre le message */
    st_al_envoi envoi;      /* envoi en cours (event nullptr : essai) */
    ge_ds title, body;
} Q;

void st_notify_now_utc(ge_ds *d)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm;
    time_t t = ts.tv_sec;
    gmtime_r(&t, &tm);
    st_ds_printf(d, "%04d-%02d-%02dT%02d:%02d:%02dZ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                 tm.tm_min, tm.tm_sec);
}

static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void chemin(ge_ds *p, const char *dir, const char *nom)
{
    ge_ds_cat(p, dir);
    if (p->len && p->s[p->len - 1] != '/') ge_ds_ch(p, '/');
    ge_ds_cat(p, nom);
}

static void kick(void)
{
    if (Q.wake && !Q.busy && !Q.dead) event_active(Q.wake, 0, 0);
}

/* Ce qui attend et ce qui a été dit, gardé pour le prochain départ. */
static void garder(void)
{
    uint64_t now = mono_ms();
    if (!Q.al || !st_al_a_garder(Q.al, !Q.ecrit || now - Q.ecrit >= ETAT_FRAIS_MS)) return;
    ge_ds p = {0}, t = {0};
    chemin(&p, Q.dir, ETAT);
    int r = !st_al_ecrire(Q.al, (int64_t)time(nullptr), &t) || p.oom ? -ENOMEM : st_cf_replace_secret(p.s, t.s, t.len);
    if (r)
        fprintf(stderr, "[alertes] état non enregistré : %s\n", strerror(-r));
    else
        Q.ecrit = now;
    ge_ds_free(&p);
    ge_ds_free(&t);
}

static void reprendre(void)
{
    ge_ds p = {0}, t = {0};
    chemin(&p, Q.dir, ETAT);
    int r = p.oom ? -ENOMEM : st_cf_read_secret(p.s, ETAT_MAX, &t);
    if (r == 0) {
        st_al_lecture l = st_al_lire(Q.al, t.s ? t.s : "", t.len, mono_ms(), (int64_t)time(nullptr));
        if (l == ST_AL_ILLISIBLE) fprintf(stderr, "[alertes] état illisible, laissé de côté : %s\n", p.s);
        if (l == ST_AL_PERIME) fprintf(stderr, "[alertes] état trop ancien, laissé de côté : %s\n", p.s);
    } else if (r != -ENOENT) {
        fprintf(stderr, "[alertes] état non relu : %s\n", strerror(-r));
    }
    ge_ds_free(&p);
    ge_ds_free(&t);
}

void st_notify_oublier(const char *dir)
{
    ge_ds p = {0};
    chemin(&p, dir, ETAT);
    if (!p.oom) (void)st_cf_remove_secret(p.s);
    ge_ds_free(&p);
}

static void deposer(const char *event, const char *key, const char *level, const char *message, bool suivie)
{
    if (!Q.enabled) return;
    ge_ds at = {0};
    st_notify_now_utc(&at);
    st_note n = {event, key, level, message, at.s ? at.s : ""};
    bool perdue = false;
    bool ok = st_al_note(Q.al, &n, suivie, mono_ms(), &perdue);
    ge_ds_free(&at);
    if (!ok)
        fprintf(stderr, "[alertes] file pleine ou mémoire épuisée, note écartée : %s %s\n", event, key);
    else if (perdue)
        fprintf(stderr, "[alertes] file pleine : une note plus ancienne, pas encore envoyée, est retirée\n");
    if (Q.busy) garder(); /* sinon écrit dès que la boucle passe */
    kick();
}

void st_notify_suivre(const char *event, const char *key, const char *level, const char *message)
{
    deposer(event, key, level, message, true);
}

void st_notify_inconnue(const char *chaine)
{
    if (Q.enabled) st_al_inconnue(Q.al, chaine, mono_ms());
}

void st_notify_publish(const char *event, const char *key, const char *level, const char *message)
{
    if (!Q.enabled) return;
    if (strcmp(event, "test") != 0) {
        deposer(event, key, level, message, false);
        return;
    }
    if (Q.n >= QUEUE_MAX) {
        note_free(&Q.items[Q.head]);
        Q.head = (Q.head + 1) % QUEUE_MAX;
        Q.n--;
    }
    ge_ds at = {0};
    st_notify_now_utc(&at);
    note n = {st_strdup(event), st_strdup(key), st_strdup(level), st_strdup(message), st_ds_take(&at)};
    if (!n.event || !n.key || !n.level || !n.message || !n.at_utc) {
        note_free(&n);
        return;
    }
    Q.items[(Q.head + Q.n) % QUEUE_MAX] = n;
    Q.n++;
    kick();
}

void st_notify_alert_event(const sj *e)
{
    const char *ev, *key, *level, *msg;
    size_t a, b, c, d;
    if (!sj_as_str(sj_get(e, "event"), &ev, &a) || !sj_as_str(sj_get(e, "key"), &key, &b) ||
        !sj_as_str(sj_get(e, "level"), &level, &c) || !sj_as_str(sj_get(e, "message"), &msg, &d))
        return;
    char *s1 = st_strndup(ev, a), *s2 = st_strndup(key, b), *s3 = st_strndup(level, c), *s4 = st_strndup(msg, d);
    if (s1 && s2 && s3 && s4) st_notify_suivre(s1, s2, s3, s4);
    free(s1);
    free(s2);
    free(s3);
    free(s4);
}

static sj *ostr(const char *s) { return s ? sj_str(s) : sj_null(); }

bool st_notify_queue_status(sj *o)
{
    size_t attente = Q.n + (Q.al ? st_al_attente(Q.al) : 0);
    return sj_set(o, "enabled", sj_bool(Q.enabled)) && sj_set(o, "pending", sj_u64(attente)) &&
           sj_set(o, "sent", sj_u64(Q.sent)) && sj_set(o, "failed", sj_u64(Q.failed)) &&
           sj_set(o, "last_sent", Q.last_sent ? sj_clone(Q.last_sent) : sj_null()) &&
           sj_set(o, "last_error", ostr(Q.last_error)) && sj_set(o, "journal_error", ostr(Q.journal_error));
}

/* `read_token(base, f)` : 1 jeton lu (taillé), 0 aucun fichier, -1 erreur (err). */
static int read_token(const char *dir, const char *f, char **tok, ge_ds *err)
{
    *tok = nullptr;
    if (!f) return 0;
    ge_ds p = {0};
    if (f[0] == '/') {
        ge_ds_cat(&p, f);
    } else {
        ge_ds_cat(&p, dir);
        if (p.len && p.s[p.len - 1] != '/') ge_ds_ch(&p, '/');
        ge_ds_cat(&p, f);
    }
    ge_ds t = {0}, e = {0};
    int r = st_cf_read_secret_err(p.s ? p.s : "", 4096, &t, &e);
    ge_ds_free(&p);
    if (r != 0) {
        ge_ds_cat(err, "lecture du secret de notification refusée: ");
        ge_ds_catn(err, e.s, e.len);
        ge_ds_free(&e);
        return -1;
    }
    ge_sv s = ge_sv_trim(ge_sv_of(t.s ? t.s : "", t.len));
    *tok = st_strndup(s.p, s.n);
    if (t.s) OPENSSL_cleanse(t.s, t.len);
    ge_ds_free(&t);
    return *tok ? 1 : -1;
}

static void free_tok(char *t)
{
    if (!t) return;
    OPENSSL_cleanse(t, strlen(t));
    free(t);
}

/* ---- courriel ------------------------------------------------------------------------- */

typedef void (*mail_cb)(void *ctx, const char *err, bool panic, bool parti);

typedef struct {
    mail_cb cb;
    void *ctx;
} mail_op;

static void mail_sent(void *ctx, const char *err, bool panic, bool parti)
{
    mail_op m = *(mail_op *)ctx;
    free(ctx);
    if (err) {
        ge_ds t = {0};
        ge_ds_cat(&t, "courriel : ");
        ge_ds_cat(&t, err);
        m.cb(m.ctx, t.s ? t.s : "", panic, parti);
        ge_ds_free(&t);
    } else {
        m.cb(m.ctx, nullptr, panic, parti);
    }
}

/* `send_mail(cfg, base, to, title, body, n)` : cb (err nullptr si envoyé) appelé une fois ; une
 * erreur d'avant le réseau est rendue tout de suite, comme le Rust qui la rend sans attendre. */
static void send_mail(struct event_base *base, const st_notify_config *cfg, const char *dir, const char *to,
                      const char *title, const char *body, const note *n, mail_cb cb, void *ctx)
{
    ge_ds err = {0};
    st_smtp_tls tls;
    char *host = nullptr, *pass = nullptr;
    uint16_t port;
    st_mail_msg msg = {0};
    if (!cfg->email_smtp) {
        ge_ds_cat(&err, "courriel : serveur SMTP absent");
        goto now;
    }
    if (!st_parse_smtp(cfg->email_smtp, &tls, &host, &port, &err)) goto now;
    if (cfg->email_user) {
        int r = read_token(dir, cfg->email_password_file, &pass, &err);
        if (r < 0) goto now;
    }
    const char *from = st_notify_email_sender(cfg);
    if (!from) {
        ge_ds_cat(&err, "courriel : expéditeur absent");
        goto now;
    }
    if (!st_mail_build(from, to, title, body, n->event, n->level, n->key, n->at_utc, (int64_t)time(nullptr), &msg,
                       &err))
        goto now;
    st_smtp_mode mode = tls == ST_SMTP_IMPLICIT ? ST_SMTP_TLS_WRAPPER : tls == ST_SMTP_STARTTLS ? ST_SMTP_TLS_REQUIRED
                                                                                                   : ST_SMTP_TLS_NONE;
    mail_op *m = malloc(sizeof *m);
    bool ok = false;
    if (m) {
        *m = (mail_op){cb, ctx};
        ok = st_smtp_send(base, mode, host, port, cfg->email_user, cfg->email_user ? (pass ? pass : "") : nullptr, &msg,
                          mail_sent, m);
        if (!ok) free(m);
    }
    st_mail_msg_free(&msg);
    free(host);
    free_tok(pass);
    if (!ok) {
        cb(ctx, "courriel : mémoire épuisée", false, false);
    }
    ge_ds_free(&err);
    return;
now:
    free(host);
    free_tok(pass);
    st_mail_msg_free(&msg);
    cb(ctx, err.s ? err.s : "", false, false);
    ge_ds_free(&err);
}

/* ---- `send` : canaux l'un après l'autre ----------------------------------------------- */

static void channel_next(void);

static void add_err(const char *e)
{
    Q.rates |= 1u << (Q.channel - 1); /* canal en cours, compté par channel_next */
    char **g = realloc(Q.errs, (Q.nerrs + 1) * sizeof *g);
    char *d = st_strdup(e);
    if (!g || !d) {
        free(d);
        if (g) Q.errs = g;
        return;
    }
    Q.errs = g;
    Q.errs[Q.nerrs++] = d;
}

/* Le serveur a pu prendre le message : requête écrite sans réponse, ou réponse qui ne dit pas le
 * contraire (429, 502 et 503 disent qu'il ne l'a pas traité). */
static bool pris_peut_etre(const st_http_result *r)
{
    if (r->kind == ST_HTTP_STATUS) return r->status != 429 && r->status != 502 && r->status != 503;
    return r->kind == ST_HTTP_REQUEST && r->partie;
}

static void http_done(void *ctx, st_http_result *r)
{
    const char *what = ctx;
    if (pris_peut_etre(r)) Q.joints |= 1u << (Q.channel - 1);
    if (Q.stopping) return;
    bool tg = strcmp(what, "telegram") == 0;
    if (r->kind == ST_HTTP_STATUS) {
        ge_ds t = {0}, x = {0};
        /* Un service peut répéter le chemin privé ou la requête dans sa réponse d’erreur. */
        st_ds_printf(&t, "%s : HTTP %d", what, r->status);
        if (tg) {
            st_http_body_excerpt(&x, r);
            st_ds_printf(&t, " %s", x.s ? x.s : "");
        }
        add_err(t.s ? t.s : "");
        ge_ds_free(&t);
        ge_ds_free(&x);
    } else if (r->kind != ST_HTTP_OK) {
        ge_ds t = {0};
        if (tg) {
            ge_ds_cat(&t, "telegram : ");
            st_http_error_text(&t, r, false);
        } else {
            /* Le chemin ou la requête peut contenir un secret. Conserver la cause
             * de l'échec, sans l'adresse ntfy ou webhook ni modification de la réponse. */
            st_http_result sans_url = *r;
            sans_url.url = nullptr;
            st_ds_printf(&t, "%s: ", what);
            st_http_error_text(&t, &sans_url, true);
        }
        add_err(t.s ? t.s : "");
        ge_ds_free(&t);
    }
    channel_next();
}

static void post(const char *what, const char *url, const st_kv *h, size_t nh, const char *body, size_t n)
{
    if (!st_http_post(Q.base, url, h, nh, body, n, http_done, (void *)what)) {
        ge_ds t = {0};
        st_ds_printf(&t, "%s: mémoire épuisée", what);
        add_err(t.s ? t.s : "");
        ge_ds_free(&t);
        channel_next();
    }
}

static void mail_done(void *ctx, const char *err, bool panic, bool parti)
{
    (void)ctx;
    if (err && parti) Q.joints |= 1u << (Q.channel - 1);
    if (Q.stopping) return;
    if (panic) {
        /* lettre a paniqué : la tâche d'envoi s'arrête pour de bon (rien n'est journalisé) ; plus
         * aucun cas depuis lettre 0.11.24 (ligne d'extension faite d'espaces passée) */
        Q.dead = true;
        Q.busy = true;
        fprintf(stderr, "[alertes] tâche d'envoi arrêtée : panique du client SMTP (ligne d'extension vide)\n");
        return;
    }
    if (err) add_err(err);
    channel_next();
}

static void journal_and_record(void);

static void channel_next(void)
{
    const st_notify_config *c = Q.cfg;
    for (;;) {
        int k = Q.channel++;
        if (k < (int)ST_AL_CANAUX && !(Q.canaux & 1u << k)) continue;
        if (k == 0 && c->ntfy) {
            char *tok;
            ge_ds e = {0};
            if (read_token(Q.dir, c->ntfy_token_file, &tok, &e) < 0) {
                add_err(e.s ? e.s : "");
                ge_ds_free(&e);
                continue;
            }
            const char *ev = Q.cur.event, *lv = Q.cur.level;
            bool resolved = strcmp(ev, "resolved") == 0, test = strcmp(ev, "test") == 0;
            const char *prio = resolved || test || strcmp(lv, "info") == 0 ? "default"
                               : strcmp(lv, "critical") == 0               ? "high"
                                                                           : "default";
            const char *tags = resolved                         ? "white_check_mark"
                               : test                           ? "bell"
                               : strcmp(lv, "critical") == 0    ? "rotating_light"
                               : strcmp(lv, "warning") == 0     ? "warning"
                                                                : "information_source";
            ge_ds auth = {0};
            st_kv h[4] = {{"title", Q.title.s ? Q.title.s : ""}, {"priority", prio}, {"tags", tags}, {"authorization", ""}};
            size_t nh = 3;
            if (tok) {
                st_ds_printf(&auth, "Bearer %s", tok);
                h[3].value = auth.s ? auth.s : "";
                nh = 4;
            }
            post("ntfy", c->ntfy, h, nh, Q.body.s ? Q.body.s : "", Q.body.len);
            free_tok(tok);
            if (auth.s) OPENSSL_cleanse(auth.s, auth.len);
            ge_ds_free(&auth);
            return;
        }
        if (k == 1 && c->webhook) {
            char *tok;
            ge_ds e = {0};
            /* le corps est construit avant la lecture du jeton (sans effet visible) */
            if (read_token(Q.dir, c->webhook_token_file, &tok, &e) < 0) {
                add_err(e.s ? e.s : "");
                ge_ds_free(&e);
                continue;
            }
            sj *o = sj_obj();
            ge_ds js = {0};
            if (o && sj_set(o, "station", sj_str(Q.station)) && sj_set(o, "event", sj_str(Q.cur.event)) &&
                sj_set(o, "key", sj_str(Q.cur.key)) && sj_set(o, "level", sj_str(Q.cur.level)) &&
                sj_set(o, "message", sj_str(Q.cur.message)) && sj_set(o, "at_utc", sj_str(Q.cur.at_utc)) &&
                sj_set(o, "title", sj_str(Q.title.s ? Q.title.s : "")))
                sj_write(&js, o);
            sj_free(o);
            ge_ds auth = {0};
            st_kv h[2] = {{"content-type", "application/json"}, {"authorization", ""}};
            size_t nh = 1;
            if (tok) {
                st_ds_printf(&auth, "Bearer %s", tok);
                h[1].value = auth.s ? auth.s : "";
                nh = 2;
            }
            post("webhook", c->webhook, h, nh, js.s ? js.s : "", js.len);
            free_tok(tok);
            if (auth.s) OPENSSL_cleanse(auth.s, auth.len);
            ge_ds_free(&auth);
            ge_ds_free(&js);
            return;
        }
        if (k == 2 && c->email_to) {
            send_mail(Q.base, c, Q.dir, c->email_to, Q.title.s ? Q.title.s : "", Q.body.s ? Q.body.s : "", &Q.cur,
                      mail_done, nullptr);
            return;
        }
        if (k == 3 && c->telegram_chat_id) {
            char *tok;
            ge_ds e = {0};
            int r = read_token(Q.dir, c->telegram_token_file, &tok, &e);
            if (r < 0) {
                add_err(e.s ? e.s : "");
                ge_ds_free(&e);
                continue;
            }
            if (r == 0) {
                add_err("telegram : jeton du robot absent");
                continue;
            }
            ge_ds url = {0}, text = {0}, js = {0};
            st_ds_printf(&url, "https://api.telegram.org/bot%s/sendMessage", tok);
            st_ds_printf(&text, "%s\n%s", Q.title.s ? Q.title.s : "", Q.body.s ? Q.body.s : "");
            sj *o = sj_obj();
            if (o && sj_set(o, "chat_id", sj_str(c->telegram_chat_id)) && sj_set(o, "text", sj_str(text.s ? text.s : "")) &&
                sj_set(o, "disable_web_page_preview", sj_bool(true)))
                sj_write(&js, o);
            sj_free(o);
            static const st_kv TH[1] = {{"content-type", "application/json"}};
            post("telegram", url.s ? url.s : "", TH, 1, js.s ? js.s : "", js.len);
            free_tok(tok);
            if (url.s) OPENSSL_cleanse(url.s, url.len);
            ge_ds_free(&url);
            ge_ds_free(&text);
            ge_ds_free(&js);
            return;
        }
        if (k >= 3) break;
    }
    journal_and_record();
}

/* ---- journal, état --------------------------------------------------------------------- */

static void set_str(char **p, const char *v)
{
    free(*p);
    *p = v ? st_strdup(v) : nullptr;
}

/* `journal(base, n, errs)` : texte de l'erreur (Display), ou nullptr. */
static void journal(ge_ds *err)
{
    st_note v = view(&Q.cur);
    ge_ds at = {0}, line = {0};
    st_notify_now_utc(&at);
    v.at_utc = at.s ? at.s : "";
    bool ok = st_notify_journal_line(&v, (const char *const *)Q.errs, Q.nerrs, &line, err);
    ge_ds_free(&at);
    if (!ok) {
        ge_ds_free(&line); /* entrée refusée (trop longue) : la ligne a pu être allouée */
        return;
    }
    ge_ds p = {0};
    ge_ds_cat(&p, Q.dir);
    if (p.len && p.s[p.len - 1] != '/') ge_ds_ch(&p, '/');
    ge_ds_cat(&p, "notifications.jsonl");
    int fd = st_ad_append(p.s ? p.s : "");
    ge_ds_free(&p);
    if (fd < 0) {
        ge_ds_cat(err, "journal des notifications : ouverture refusée");
    } else {
        struct stat st;
        if (fstat(fd, &st) != 0) {
            int e = errno;
            st_ds_printf(err, "%s (os error %d)", strerror(e), e);
        } else if ((uint64_t)st.st_size + line.len > JOURNAL_MAX) {
            ge_ds_cat(err, "journal des notifications : plein (8 Mio)");
        } else {
            size_t off = 0;
            while (off < line.len) {
                ssize_t w = write(fd, line.s + off, line.len - off);
                if (w < 0 && errno == EINTR) continue;
                if (w <= 0) {
                    ge_ds_cat(err, "journal des notifications : écriture impossible");
                    break;
                }
                off += (size_t)w;
            }
        }
        close(fd);
    }
    ge_ds_free(&line);
}

static void pause_done(evutil_socket_t fd, short what, void *arg);

static void envoi_fini(void);

static void erreurs(ge_ds *d)
{
    for (size_t i = 0; i < Q.nerrs; i++) {
        if (i) ge_ds_cat(d, " ; ");
        ge_ds_cat(d, Q.errs[i]);
    }
}

static void journal_and_record(void)
{
    /* Un nouvel essai encore raté ne remplit ni le journal ni les compteurs : seule la dernière erreur suit. */
    if (Q.envoi.event && !Q.envoi.premier && Q.rates == Q.canaux) {
        ge_ds e = {0};
        erreurs(&e);
        set_str(&Q.last_error, e.s ? e.s : "");
        ge_ds_free(&e);
        envoi_fini();
        return;
    }
    ge_ds je = {0};
    journal(&je);
    set_str(&Q.journal_error, je.len ? je.s : nullptr);
    ge_ds_free(&je);
    /* record */
    if (!Q.nerrs) {
        Q.sent++;
        /* un autre canal, laissé de côté le temps de son attente, peut être toujours en échec */
        if (!Q.envoi.event) st_al_retabli(Q.al, Q.canaux);
        if (!st_al_autre_en_echec(Q.al, Q.canaux)) set_str(&Q.last_error, nullptr);
        fprintf(stderr, "[alertes] envoyé : %s %s\n", Q.cur.event, Q.cur.key);
    } else {
        Q.failed++;
        ge_ds e = {0};
        erreurs(&e);
        fprintf(stderr, "[alertes] échec %s %s : %s\n", Q.cur.event, Q.cur.key, e.s ? e.s : "");
        ge_ds w = {0};
        st_ds_printf(&w, "[alertes] échec %s %s : %s", Q.cur.event, Q.cur.key, e.s ? e.s : "");
        st_hub_report("warning", "station_core::notify", w.s ? w.s : "");
        ge_ds_free(&w);
        set_str(&Q.last_error, e.s ? e.s : "");
        ge_ds_free(&e);
    }
    sj *o = sj_obj();
    if (o && sj_set(o, "at_utc", sj_str(Q.cur.at_utc)) && sj_set(o, "event", sj_str(Q.cur.event)) &&
        sj_set(o, "key", sj_str(Q.cur.key)) && sj_set(o, "level", sj_str(Q.cur.level)) &&
        sj_set(o, "message", sj_str(Q.cur.message)) && sj_set(o, "ok", sj_bool(Q.nerrs == 0))) {
        sj_free(Q.last_sent);
        Q.last_sent = o;
    } else {
        sj_free(o);
    }
    envoi_fini();
}

static void envoi_fini(void)
{
    if (Q.envoi.event) st_al_resultat(Q.al, &Q.envoi, Q.rates, Q.joints, mono_ms());
    garder();
    for (size_t i = 0; i < Q.nerrs; i++) free(Q.errs[i]);
    free(Q.errs);
    Q.errs = nullptr;
    Q.nerrs = 0;
    note_free(&Q.cur);
    ge_ds_free(&Q.title);
    ge_ds_free(&Q.body);
    /* un envoi par seconde au plus */
    struct timeval tv = {1, 0};
    event_add(Q.pause, &tv);
}

/* Boucle : l'envoi d'essai suivant, sinon l'alerte suivante, sinon l'attente. */
static void process(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    (void)arg;
    if (Q.busy || Q.dead) return;
    bool tard = false;
    if (Q.n) {
        Q.cur = Q.items[Q.head];
        Q.items[Q.head] = (note){0};
        Q.head = (Q.head + 1) % QUEUE_MAX;
        Q.n--;
        Q.canaux = st_al_canaux(Q.al);
    } else {
        uint64_t now = mono_ms(), reveil;
        bool partir = st_al_choisir(Q.al, now, &Q.envoi, &reveil);
        garder();
        if (!partir) {
            uint64_t ms = reveil > now && reveil - now < ETAT_FRAIS_MS ? reveil - now : ETAT_FRAIS_MS;
            struct timeval tv = {(time_t)(ms / 1000u), (suseconds_t)(ms % 1000u * 1000u)};
            event_add(Q.reveil, &tv);
            return;
        }
        const st_al_envoi *e = &Q.envoi;
        Q.cur = (note){st_strdup(e->event), st_strdup(e->key), st_strdup(e->level), st_strdup(e->message),
                       st_strdup(e->at_utc)};
        Q.canaux = e->canaux;
        tard = e->tard;
    }
    Q.busy = true;
    Q.channel = 0;
    Q.rates = Q.joints = 0;
    if (!Q.cur.event || !Q.cur.key || !Q.cur.level || !Q.cur.message || !Q.cur.at_utc) {
        Q.rates = Q.canaux; /* mémoire épuisée : refait plus tard */
        envoi_fini();
        return;
    }
    st_note v = view(&Q.cur);
    ge_ds_catn(&Q.title, "", 0);
    ge_ds_catn(&Q.body, "", 0);
    st_notify_texts(Q.station, &v, &Q.title, &Q.body);
    if (tard) st_ds_printf(&Q.body, " (constaté à %s)", Q.cur.at_utc);
    channel_next();
}

static void pause_done(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    (void)arg;
    Q.busy = false;
    process(-1, 0, nullptr);
}

bool st_notify_run_start(struct event_base *base, const st_notify_config *cfg, const char *dir, const char *station)
{
    Q.enabled = true;
    Q.base = base;
    Q.cfg = cfg;
    Q.dir = st_strdup(dir);
    Q.station = st_strdup(station ? station : "");
    Q.wake = event_new(base, -1, 0, process, nullptr);
    Q.pause = evtimer_new(base, pause_done, nullptr);
    Q.reveil = evtimer_new(base, process, nullptr);
    Q.al = st_al_new(cfg);
    if (!Q.dir || !Q.station || !Q.wake || !Q.pause || !Q.reveil || !Q.al) {
        st_notify_run_stop();
        return false;
    }
    reprendre();
    st_notify_publish("start", "start", "info", "station démarrée (version " CORE_VERSION ")");
    return true;
}

void st_notify_run_stop(void)
{
    Q.stopping = true;
    st_netc_abort_all();
    while (Q.n) {
        note_free(&Q.items[Q.head]);
        Q.head = (Q.head + 1) % QUEUE_MAX;
        Q.n--;
    }
    /* un envoi coupé en route est refait au prochain départ, sur le canal en cours et les suivants */
    if (Q.envoi.event) {
        unsigned servis = Q.channel > 0 ? (1u << (Q.channel - 1)) - 1 : 0;
        st_al_resultat(Q.al, &Q.envoi, Q.rates | (Q.canaux & ~servis), Q.joints, mono_ms());
    }
    garder();
    st_al_free(Q.al);
    if (Q.wake) event_free(Q.wake);
    if (Q.reveil) event_free(Q.reveil);
    if (Q.pause) event_free(Q.pause);
    sj_free(Q.last_sent);
    free(Q.last_error);
    free(Q.journal_error);
    free(Q.dir);
    free(Q.station);
    for (size_t i = 0; i < Q.nerrs; i++) free(Q.errs[i]);
    free(Q.errs);
    note_free(&Q.cur);
    ge_ds_free(&Q.title);
    ge_ds_free(&Q.body);
    memset(&Q, 0, sizeof Q);
}

/* ---- « mot de passe oublié » ------------------------------------------------------------- */

typedef struct {
    note n;
} reset_ctx;

static void reset_done(void *ctx, const char *err, bool panic, bool parti)
{
    (void)parti;
    reset_ctx *r = ctx;
    if (err && !panic) fprintf(stderr, "mot de passe oublié : courriel non envoyé (%s)\n", err);
    note_free(&r->n);
    free(r);
}

void st_notify_send_reset_mail(struct event_base *base, const st_notify_config *cfg, const char *dir, const char *body)
{
    if (!cfg->email_to) {
        fprintf(stderr, "mot de passe oublié : courriel non envoyé (courriel : destinataire absent)\n");
        return;
    }
    reset_ctx *r = calloc(1, sizeof *r);
    if (!r) return;
    ge_ds at = {0};
    st_notify_now_utc(&at);
    r->n = (note){st_strdup("reset"), st_strdup("securite"), st_strdup("warning"), st_strdup(body), st_ds_take(&at)};
    if (!r->n.event || !r->n.key || !r->n.level || !r->n.message || !r->n.at_utc) {
        note_free(&r->n);
        free(r);
        return;
    }
    send_mail(base, cfg, dir, cfg->email_to, "Station : mot de passe oublié", body, &r->n, reset_done, r);
}
