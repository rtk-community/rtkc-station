/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* File des alertes envoyées : voir st_alertes.h. */
#include "station/st_alertes.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/sha.h>

#include "../../station/src/st_util.h"

#define VERSION_ETAT 1u

static const char *const NOMS[ST_AL_CANAUX] = {"ntfy", "webhook", "courriel", "telegram"};

/* Note partagée par les canaux. */
typedef struct {
    unsigned ref;
    char *event, *level, *message, *at_utc;
    uint64_t seq, t;
    unsigned rang;
    bool suivie, fin, ancienne;
} note;

typedef enum { RIEN = 0, PANNE, FIN } annonce_t;

/* Une alerte sur un canal. */
typedef struct {
    note *p;      /* en attente ou en cours d'envoi */
    note *suite;  /* arrivée pendant l'envoi de p */
    bool vol;     /* p est en cours d'envoi */
    bool finie;   /* panne terminée avant l'envoi, « résolu » non voulu : dit dans son message */
    unsigned autres; /* notes sans fin remplacées par p avant d'avoir pu partir */
    unsigned ecartees; /* notes sans fin perdues pendant l'envoi de p, à compter avec la suivante */
    unsigned essais;
    unsigned doutes; /* essais de p que le serveur a pu prendre malgré l'échec */
    uint64_t retour; /* pas de nouvel essai de p avant cet instant */
    annonce_t annonce; /* dernier état reçu par le destinataire */
    unsigned rang;     /* son niveau */
    uint64_t t_panne[4], t_fin; /* derniers envois, par niveau ; 0 : aucun */
} etat;

typedef struct {
    char *key;
    etat c[ST_AL_CANAUX];
    /* dernier état constaté par la surveillance */
    bool ouverte;
    char *level, *message;
    uint64_t reprise; /* ouverte avant le redémarrage : dite résolue à cet instant ; 0 : sans objet */
    uint64_t usage;
} entree;

struct st_alertes {
    const st_notify_config *cfg;
    entree *v[ST_AL_MAX];
    size_t n;
    uint64_t seq;
    unsigned actifs;
    char dest[ST_AL_CANAUX][17]; /* empreinte du destinataire */
    uint64_t retour[ST_AL_CANAUX];
    unsigned echecs[ST_AL_CANAUX];
    bool sale;
};

static void lacher(note **p)
{
    note *n = *p;
    *p = nullptr;
    if (!n || --n->ref) return;
    free(n->event);
    free(n->level);
    free(n->message);
    free(n->at_utc);
    free(n);
}

static note *note_new(st_alertes *a, const st_note *s, bool suivie, uint64_t now)
{
    note *n = calloc(1, sizeof *n);
    if (!n) return nullptr;
    *n = (note){.ref = 1, .event = st_strdup(s->event), .level = st_strdup(s->level),
                .message = st_strdup(s->message), .at_utc = st_strdup(s->at_utc), .seq = ++a->seq, .t = now,
                .rang = (unsigned)st_notify_rang(s->level), .suivie = suivie,
                .fin = suivie && strcmp(s->event, "resolved") == 0};
    if (!n->event || !n->level || !n->message || !n->at_utc) lacher(&n);
    return n;
}

static void entree_free(entree *e)
{
    if (!e) return;
    for (size_t k = 0; k < ST_AL_CANAUX; k++) {
        lacher(&e->c[k].p);
        lacher(&e->c[k].suite);
    }
    free(e->key);
    free(e->level);
    free(e->message);
    free(e);
}

static void empreinte(char out[17], const char *s)
{
    unsigned char h[SHA256_DIGEST_LENGTH];
    out[0] = 0;
    if (!s) return;
    SHA256((const unsigned char *)s, strlen(s), h);
    for (size_t i = 0; i < 8; i++) snprintf(out + 2 * i, 3, "%02x", h[i]);
}

st_alertes *st_al_new(const st_notify_config *cfg)
{
    st_alertes *a = calloc(1, sizeof *a);
    if (!a) return nullptr;
    a->cfg = cfg;
    const char *d[ST_AL_CANAUX] = {cfg->ntfy, cfg->webhook, cfg->email_to, cfg->telegram_chat_id};
    for (size_t k = 0; k < ST_AL_CANAUX; k++) {
        if (d[k]) a->actifs |= 1u << k;
        empreinte(a->dest[k], d[k]);
    }
    return a;
}

void st_al_free(st_alertes *a)
{
    if (!a) return;
    for (size_t i = 0; i < a->n; i++) entree_free(a->v[i]);
    free(a);
}

void st_al_envoi_free(st_al_envoi *e)
{
    free(e->event);
    free(e->key);
    free(e->level);
    free(e->message);
    free(e->at_utc);
    *e = (st_al_envoi){0};
}

/* ---- décisions ------------------------------------------------------------------------------ */

static uint64_t max64(uint64_t x, uint64_t y) { return x > y ? x : y; }
static uint64_t min64(uint64_t x, uint64_t y) { return x < y ? x : y; }

static unsigned rang_min(const st_alertes *a)
{
    return (unsigned)st_notify_rang(a->cfg->min_level ? a->cfg->min_level : "warning");
}

/* Fin du silence pour cette note : une panne attend la dernière panne au moins aussi grave (une
 * aggravation n'attend pas), une fin attend la dernière fin. */
static uint64_t fin_silence(const st_alertes *a, const etat *c, const note *n)
{
    uint64_t t = n->fin ? c->t_fin : 0;
    for (unsigned r = n->rang; !n->fin && r < 4; r++) t = max64(t, c->t_panne[r]);
    /* quiet_s ≤ 86 400 après validation */
    return t && a->cfg->quiet_s ? t + a->cfg->quiet_s * 1000u : 0;
}

/* Silence passé, ou sans objet : cette note a déjà pu être reçue, ses essais ont leur propre attente. */
static bool peut_partir(const st_alertes *a, const etat *c, uint64_t now)
{
    return c->doutes || fin_silence(a, c, c->p) <= now;
}

static void vider(etat *c)
{
    lacher(&c->p);
    c->finie = false;
    c->autres = c->essais = c->doutes = 0;
    c->retour = 0;
}

static void poser(etat *c, note *n)
{
    if (c->p == n) return;
    bool isolees = c->p && !c->p->suivie && !n->suivie;
    unsigned autres = isolees ? c->autres + 1 : 0;
    vider(c);
    n->ref++;
    c->p = n;
    c->autres = autres;
}

/* Une note arrive sur un canal. */
static void arrivee(const st_alertes *a, etat *c, note *n, uint64_t now)
{
    if (c->vol) {
        if (c->suite && !n->suivie && c->suite->rang > n->rang) {
            if (n->rang >= rang_min(a)) c->ecartees++;
            return;
        }
        if (c->suite && !c->suite->suivie && !n->suivie && c->suite->rang >= rang_min(a)) c->ecartees++;
        lacher(&c->suite);
        n->ref++;
        c->suite = n;
        return;
    }
    bool panne_attend = c->p && c->p->suivie && !c->p->fin;
    bool partait = panne_attend && peut_partir(a, c, now);
    if (n->fin) {
        bool annoncer = c->annonce == PANNE || (c->p && c->p->fin) ||
                        (c->annonce == RIEN && !panne_attend && n->rang >= rang_min(a));
        if (partait) {
            /* jamais dite, alors qu'elle devait partir : la fin seule la dit */
            if (a->cfg->resolved)
                poser(c, n);
            else
                c->finie = true;
            return;
        }
        if (panne_attend) vider(c);
        if (!annoncer) return;
        if (a->cfg->resolved)
            poser(c, n);
        else
            c->annonce = FIN;
        return;
    }
    /* Une note sans fin ne prend pas la place d'une note plus grave qui attend : elle y est comptée. */
    if (!n->suivie && c->p && c->p->rang > n->rang) {
        if (!c->p->suivie && n->rang >= rang_min(a)) c->autres++;
        return;
    }
    bool suit = strcmp(n->event, "changed") == 0 && n->suivie && (c->annonce == PANNE || partait);
    if (n->rang >= rang_min(a) || suit)
        poser(c, n);
    else if (panne_attend && n->suivie)
        vider(c);
}

/* La note arrivée pendant un envoi prend sa place, avec le compte de celles perdues entre-temps. */
static void reprendre(const st_alertes *a, etat *c, note *s, uint64_t now)
{
    if (s) arrivee(a, c, s, now);
    lacher(&s);
    if (c->p && !c->p->suivie) c->autres += c->ecartees;
    c->ecartees = 0;
}

/* ---- table ---------------------------------------------------------------------------------- */

static bool attend(const entree *e)
{
    for (size_t k = 0; k < ST_AL_CANAUX; k++)
        if (e->c[k].p || e->c[k].suite) return true;
    return false;
}

static bool en_vol(const entree *e)
{
    for (size_t k = 0; k < ST_AL_CANAUX; k++)
        if (e->c[k].vol) return true;
    return false;
}

/* Ce que perd la file si l'entrée est retirée : 0 rien, 1 le suivi, 2 et plus une note en attente. */
static unsigned poids(const entree *e)
{
    unsigned r = 0;
    for (size_t k = 0; k < ST_AL_CANAUX; k++) {
        const etat *c = &e->c[k];
        if (c->p) r = r > 2 + c->p->rang ? r : 2 + c->p->rang;
        if (!r && c->annonce == PANNE) r = 1;
    }
    return r ? r : e->ouverte;
}

static entree *entree_de(st_alertes *a, const char *key, unsigned rang, bool *perdue)
{
    for (size_t i = 0; i < a->n; i++)
        if (strcmp(a->v[i]->key, key) == 0) return a->v[i];
    if (a->n == ST_AL_MAX) {
        size_t w = SIZE_MAX;
        for (size_t i = 0; i < a->n; i++) {
            if (en_vol(a->v[i])) continue;
            if (w == SIZE_MAX || poids(a->v[i]) < poids(a->v[w]) ||
                (poids(a->v[i]) == poids(a->v[w]) && a->v[i]->usage < a->v[w]->usage))
                w = i;
        }
        if (w == SIZE_MAX || poids(a->v[w]) > 2 + rang) return nullptr;
        if (perdue) *perdue = attend(a->v[w]);
        entree_free(a->v[w]);
        a->v[w] = a->v[--a->n];
    }
    entree *e = calloc(1, sizeof *e);
    if (!e) return nullptr;
    e->key = st_strdup(key);
    if (!e->key) {
        free(e);
        return nullptr;
    }
    a->v[a->n++] = e;
    return e;
}

static bool remplacer(char **p, const char *v)
{
    char *d = st_strdup(v);
    if (!d) return false;
    free(*p);
    *p = d;
    return true;
}

/* Même sujet : la clé, sauf pour une sortie, désignée par son rang ; son nom est le texte jusqu'à « : ». */
static bool meme_sujet(const char *key, const char *x, const char *y)
{
    if (strncmp(key, "output:", 7) != 0) return true;
    const char *i = strstr(x, " : "), *j = strstr(y, " : ");
    if (!i || !j) return true;
    return i - x == j - y && memcmp(x, y, (size_t)(i - x)) == 0;
}

static bool panne_connue(const etat *c)
{
    return c->annonce == PANNE || (c->p && c->p->suivie && !c->p->fin);
}

/* Panne d'avant le redémarrage, constatée à nouveau : déjà dite à ce niveau, elle n'est pas redite. */
static bool deja_dite(etat *c, const note *n)
{
    if (c->p && !c->p->fin) return c->p->rang == n->rang;
    if (c->annonce != PANNE || c->rang != n->rang) return false;
    if (!c->vol) vider(c); /* fin pas encore partie : elle ne vaut plus */
    return true;
}

bool st_al_note(st_alertes *a, const st_note *s, bool suivie, uint64_t now, bool *perdue)
{
    if (perdue) *perdue = false;
    note *n = note_new(a, s, suivie, now);
    if (!n) return false;
    /* Une note sans fin sous le niveau voulu ne laisse aucune trace. */
    if (!suivie && n->rang < rang_min(a)) {
        lacher(&n);
        return true;
    }
    entree *e = entree_de(a, s->key, n->rang, perdue);
    bool ok = e != nullptr;
    if (e) {
        e->usage = n->seq;
        bool redite = e->reprise && e->ouverte && strcmp(s->event, "raised") == 0 &&
                      meme_sujet(s->key, e->message, s->message);
        e->reprise = 0;
        if (suivie) {
            e->ouverte = !n->fin;
            if (!n->fin) ok = remplacer(&e->level, s->level) && remplacer(&e->message, s->message);
            if (!ok) e->ouverte = false;
        }
        /* même panne qu'avant le redémarrage, à un autre niveau : un changement pour qui la connaît */
        st_note autre = {"changed", s->key, s->level, s->message, s->at_utc};
        note *ch = redite ? note_new(a, &autre, true, now) : nullptr;
        for (size_t k = 0; k < ST_AL_CANAUX; k++) {
            if (!(a->actifs & 1u << k)) continue;
            if (redite && deja_dite(&e->c[k], n)) continue;
            arrivee(a, &e->c[k], ch && panne_connue(&e->c[k]) ? ch : n, now);
        }
        lacher(&ch);
        a->sale = true;
    }
    lacher(&n);
    return ok;
}

/* La clé nomme cette chaîne : « sujet:chaîne[:suite] », ou « agents:sujet@chaîne[,chaîne…][:suite] ». */
static bool de_chaine(const char *key, const char *chaine)
{
    const char *c = strchr(key, ':');
    if (!c) return false;
    const char *arobase = strncmp(key, "agents:", 7) == 0 ? strchr(c + 1, '@') : nullptr;
    size_t l = strlen(chaine);
    for (const char *p = (arobase ? arobase : c) + 1;; p++) {
        size_t n = strcspn(p, arobase ? ",:" : ":");
        if (n == l && memcmp(p, chaine, l) == 0) return true;
        p += n;
        if (*p != ',') return false;
    }
}

/* Temps laissé à une alerte d'avant le redémarrage pour être constatée à nouveau. Les diagnostics des
 * agents (clé « agents:classe@chaînes », st_agents.c) demandent des mesures sur 20 min, 2 h ou 6 h. */
static uint64_t delai_reprise(const char *key)
{
    static const struct {
        const char *classe;
        uint64_t minutes;
    } T[] = {{"diag.disk", 420},          {"diag.memory", 420},       {"diag.unplugged", 420},
             {"diag.antenna", 180},       {"diag.sky", 180},          {"diag.interference", 180},
             {"diag.constellation", 180}, {"diag.receiver_rf", 180},  {"diag.latency", 180},
             {"diag.receiver_flapping", 180}, {"", 30}};
    if (strncmp(key, "agents:", 7) != 0) return ST_AL_REPRISE_MS;
    size_t i = 0;
    while (strncmp(key + 7, T[i].classe, strlen(T[i].classe)) != 0) i++;
    return T[i].minutes * 60000u;
}

void st_al_inconnue(st_alertes *a, const char *chaine, uint64_t now)
{
    for (size_t i = 0; i < a->n; i++)
        if (a->v[i]->reprise && de_chaine(a->v[i]->key, chaine))
            a->v[i]->reprise = now + delai_reprise(a->v[i]->key);
}

/* Pannes d'avant le redémarrage que plus rien ne constate : résolues, pour qui les a apprises. */
static uint64_t reprises(st_alertes *a, uint64_t now)
{
    uint64_t suivant = 0;
    for (size_t i = 0; i < a->n; i++) {
        entree *e = a->v[i];
        if (!e->reprise) continue;
        if (e->reprise > now) {
            suivant = suivant ? min64(suivant, e->reprise) : e->reprise;
            continue;
        }
        ge_ds m = {0}, at = {0};
        st_ds_printf(&m, "%s (plus constaté depuis le redémarrage de la station)", e->message);
        st_notify_now_utc(&at);
        st_note s = {"resolved", e->key, e->level, m.s ? m.s : "", at.s ? at.s : ""};
        note *n = m.oom || at.oom ? nullptr : note_new(a, &s, true, now);
        ge_ds_free(&m);
        ge_ds_free(&at);
        if (!n) continue;
        for (size_t k = 0; k < ST_AL_CANAUX; k++)
            if (a->actifs & 1u << k && (e->c[k].annonce == PANNE || e->c[k].p)) arrivee(a, &e->c[k], n, now);
        lacher(&n);
        e->reprise = 0;
        e->ouverte = false;
        a->sale = true;
    }
    return suivant;
}

/* ---- envois --------------------------------------------------------------------------------- */

static uint64_t echeance(const st_alertes *a, const entree *e, size_t k)
{
    const etat *c = &e->c[k];
    return max64(max64(a->retour[k], c->retour), c->doutes ? 0 : fin_silence(a, c, c->p));
}

bool st_al_choisir(st_alertes *a, uint64_t now, st_al_envoi *out, uint64_t *reveil)
{
    uint64_t r = reprises(a, now);
    entree *best = nullptr;
    size_t kb = 0;
    *out = (st_al_envoi){0};
    for (size_t i = 0; i < a->n; i++) {
        entree *e = a->v[i];
        for (size_t k = 0; k < ST_AL_CANAUX; k++) {
            const etat *c = &e->c[k];
            if (!c->p || c->vol) continue;
            uint64_t t = echeance(a, e, k);
            if (t > now) {
                r = r ? min64(r, t) : t;
                continue;
            }
            /* les moins essayées d'abord : une note toujours refusée ne bouche pas la file */
            const etat *b = best ? &best->c[kb] : nullptr;
            if (!b || c->essais < b->essais || (c->essais == b->essais && c->p->seq < b->p->seq)) {
                best = e;
                kb = k;
            }
        }
    }
    *reveil = r;
    if (!best) return false;
    const etat *b = &best->c[kb];
    const note *n = b->p;
    ge_ds m = {0};
    ge_ds_cat(&m, n->message);
    if (b->finie) ge_ds_cat(&m, " (terminé avant l'envoi)");
    if (b->autres) st_ds_printf(&m, " (et %u autre(s) du même type, non envoyée(s))", b->autres);
    *out = (st_al_envoi){.event = st_strdup(n->event), .key = st_strdup(best->key), .level = st_strdup(n->level),
                         .message = st_ds_take(&m), .at_utc = st_strdup(n->at_utc), .entree = best,
                         .tard = n->ancienne || now - n->t > ST_AL_TARD_MS};
    if (!out->event || !out->key || !out->level || !out->message || !out->at_utc) {
        st_al_envoi_free(out);
        *reveil = now + ST_AL_ATTENTE_MIN_MS;
        return false;
    }
    bool finie = b->finie;
    unsigned autres = b->autres;
    for (size_t k = 0; k < ST_AL_CANAUX; k++) {
        etat *c = &best->c[k];
        if (c->p != n || c->vol || c->finie != finie || c->autres != autres || echeance(a, best, k) > now) continue;
        c->vol = true;
        out->canaux |= 1u << k;
        out->premier |= c->essais == 0;
    }
    return true;
}

/* Note partie, reçue ou peut-être reçue : elle ouvre son silence. */
static void compter(etat *c, uint64_t now)
{
    if (c->p->fin)
        c->t_fin = now;
    else
        c->t_panne[c->p->rang & 3u] = now;
}

void st_al_resultat(st_alertes *a, st_al_envoi *env, unsigned rates, unsigned joints, uint64_t now)
{
    /* serveur joint : chaque essai peut être une copie de plus */
    static const uint64_t DOUTE_MS[] = {60000, 600000, 3600000, 21600000, 86400000};
    entree *e = env->entree;
    for (size_t k = 0; e && k < ST_AL_CANAUX; k++) {
        if (!(env->canaux & 1u << k)) continue;
        etat *c = &e->c[k];
        c->vol = false;
        if (rates & 1u << k) {
            c->essais++;
            unsigned p = a->echecs[k]++;
            uint64_t d = p > 6 ? ST_AL_ATTENTE_MAX_MS : (uint64_t)ST_AL_ATTENTE_MIN_MS << p;
            a->retour[k] = now + min64(d, ST_AL_ATTENTE_MAX_MS);
            if (joints & 1u << k) {
                c->retour = now + DOUTE_MS[min64(c->doutes++, sizeof DOUTE_MS / sizeof *DOUTE_MS - 1)];
                compter(c, now);
            }
        } else {
            a->echecs[k] = 0;
            a->retour[k] = 0;
            const note *n = c->p;
            compter(c, now);
            if (n->suivie) {
                c->annonce = n->fin || c->finie ? FIN : PANNE;
                c->rang = n->rang;
            }
            vider(c);
        }
        note *s = c->suite;
        c->suite = nullptr;
        reprendre(a, c, s, now);
    }
    a->sale = true;
    st_al_envoi_free(env);
}

unsigned st_al_canaux(const st_alertes *a) { return a->actifs; }

void st_al_retabli(st_alertes *a, unsigned canaux)
{
    for (size_t k = 0; k < ST_AL_CANAUX; k++)
        if (canaux & 1u << k) {
            a->echecs[k] = 0;
            a->retour[k] = 0;
            for (size_t i = 0; i < a->n; i++) a->v[i]->c[k].retour = 0;
        }
}

bool st_al_autre_en_echec(const st_alertes *a, unsigned canaux)
{
    for (size_t k = 0; k < ST_AL_CANAUX; k++)
        if (a->echecs[k] && !(canaux & 1u << k)) return true;
    return false;
}

size_t st_al_attente(const st_alertes *a)
{
    size_t n = 0;
    for (size_t i = 0; i < a->n; i++) n += attend(a->v[i]);
    return n;
}

/* ---- état gardé ------------------------------------------------------------------------------ */

bool st_al_a_garder(st_alertes *a, bool dater)
{
    bool s = a->sale || (dater && a->n);
    a->sale = false;
    return s;
}

static sj *note_json(const note *n)
{
    sj *j = sj_obj();
    if (j && sj_set(j, "event", sj_str(n->event)) && sj_set(j, "level", sj_str(n->level)) &&
        sj_set(j, "message", sj_str(n->message)) && sj_set(j, "at_utc", sj_str(n->at_utc)) &&
        sj_set(j, "seq", sj_u64(n->seq)) && sj_set(j, "suivie", sj_bool(n->suivie)))
        return j;
    sj_free(j);
    return nullptr;
}

static sj *etat_json(const etat *c, const char *dest)
{
    sj *o = sj_obj();
    bool ok = o && sj_set(o, "dest", sj_str(dest)) && sj_set(o, "annonce", sj_u64(c->annonce)) &&
              sj_set(o, "rang", sj_u64(c->rang));
    if (ok && c->p)
        ok = sj_set(o, "note", note_json(c->p)) && sj_set(o, "finie", sj_bool(c->finie)) &&
             sj_set(o, "autres", sj_u64(c->autres)) && sj_set(o, "doutes", sj_u64(c->doutes));
    /* arrivée pendant l'envoi de p : elle dit l'état réel si la Station s'arrête là */
    if (ok && c->suite) ok = sj_set(o, "suite", note_json(c->suite)) && sj_set(o, "ecartees", sj_u64(c->ecartees));
    if (ok) return o;
    sj_free(o);
    return nullptr;
}

bool st_al_ecrire(const st_alertes *a, int64_t utc, ge_ds *out)
{
    sj *root = sj_obj(), *l = sj_arr();
    bool ok = root && l;
    for (size_t i = 0; ok && i < a->n; i++) {
        const entree *e = a->v[i];
        if (!poids(e)) continue;
        sj *o = sj_obj(), *cs = sj_obj();
        ok = o && cs && sj_set(o, "key", sj_str(e->key));
        if (ok && e->ouverte) ok = sj_set(o, "level", sj_str(e->level)) && sj_set(o, "message", sj_str(e->message));
        for (size_t k = 0; ok && k < ST_AL_CANAUX; k++) {
            const etat *c = &e->c[k];
            if (c->p || c->annonce == PANNE) ok = sj_set(cs, NOMS[k], etat_json(c, a->dest[k]));
        }
        if (ok) {
            ok = sj_set(o, "canaux", cs);
            cs = nullptr;
        }
        sj_free(cs);
        if (!ok) {
            sj_free(o);
            break;
        }
        ok = sj_push(l, o);
    }
    if (ok) {
        ok = sj_set(root, "version", sj_u64(VERSION_ETAT)) &&
             sj_set(root, "ecrit", sj_u64(utc > 0 ? (uint64_t)utc : 0)) && sj_set(root, "alertes", l);
        l = nullptr;
    }
    if (ok) sj_write(out, root);
    sj_free(l);
    sj_free(root);
    return ok && !out->oom;
}

static char *texte(const sj *o, const char *k)
{
    const char *p;
    size_t n;
    if (!sj_as_str(sj_get(o, k), &p, &n) || memchr(p, 0, n)) return nullptr;
    return st_strndup(p, n);
}

static bool vrai(const sj *o, const char *k)
{
    bool b = false;
    return sj_as_bool(sj_get(o, k), &b) && b;
}

static unsigned borne(const sj *o, const char *k, unsigned max)
{
    uint64_t u = 0;
    return sj_as_u64(sj_get(o, k), &u) && u <= max ? (unsigned)u : 0;
}

static note *note_lue(st_alertes *a, const sj *j, uint64_t now)
{
    if (!j) return nullptr;
    char *ev = texte(j, "event"), *lv = texte(j, "level"), *ms = texte(j, "message"), *at = texte(j, "at_utc");
    note *n = nullptr;
    if (ev && lv && ms && at) {
        st_note s = {ev, "", lv, ms, at};
        n = note_new(a, &s, vrai(j, "suivie"), now);
        uint64_t seq = 0;
        if (n) {
            n->ancienne = true;
            if (sj_as_u64(sj_get(j, "seq"), &seq) && seq < UINT32_MAX) n->seq = seq;
        }
    }
    free(ev);
    free(lv);
    free(ms);
    free(at);
    return n;
}

static void lire_etat(st_alertes *a, etat *c, const sj *o, const char *dest, uint64_t now)
{
    /* un autre destinataire n'a rien reçu ; la panne qui attendait lui est envoyée, pas une fin seule */
    char *d = texte(o, "dest");
    bool meme = d && strcmp(d, dest) == 0;
    free(d);
    if (meme) {
        c->annonce = (annonce_t)borne(o, "annonce", FIN);
        c->rang = borne(o, "rang", 3);
    }
    c->p = note_lue(a, sj_get(o, "note"), now);
    if (c->p) {
        c->finie = vrai(o, "finie");
        c->autres = borne(o, "autres", 1000000);
        c->doutes = meme ? borne(o, "doutes", 1000000) : 0;
        /* des redémarrages répétés n'en font pas autant de copies */
        if (c->doutes) c->retour = now + ST_AL_ATTENTE_MAX_MS;
    }
    c->ecartees = borne(o, "ecartees", 1000000);
    reprendre(a, c, note_lue(a, sj_get(o, "suite"), now), now);
    if (!meme && c->p && (c->p->fin || c->finie)) vider(c);
}

/* Les canaux d'une même note la partagent à nouveau : un seul envoi, une seule ligne de journal. */
static void partager(entree *e)
{
    for (size_t k = 1; k < ST_AL_CANAUX; k++)
        for (size_t i = 0; i < k; i++) {
            note *p = e->c[i].p, *q = e->c[k].p;
            if (!p || !q || p == q || p->seq != q->seq || strcmp(p->event, q->event) || strcmp(p->level, q->level) ||
                strcmp(p->message, q->message) || strcmp(p->at_utc, q->at_utc) || p->suivie != q->suivie)
                continue;
            lacher(&e->c[k].p);
            p->ref++;
            e->c[k].p = p;
        }
}

st_al_lecture st_al_lire(st_alertes *a, const char *s, size_t n, uint64_t now, int64_t utc)
{
    sj *root = sj_parse(s, n);
    uint64_t v = 0, ecrit = 0;
    if (!root || !sj_as_u64(sj_get(root, "version"), &v) || v != VERSION_ETAT ||
        !sj_as_u64(sj_get(root, "ecrit"), &ecrit)) {
        sj_free(root);
        return ST_AL_ILLISIBLE;
    }
    if (utc > ST_AL_AGE_MAX_S && ecrit < (uint64_t)(utc - ST_AL_AGE_MAX_S)) {
        sj_free(root);
        return ST_AL_PERIME;
    }
    const sj *l = sj_get(root, "alertes");
    uint64_t haut = 0;
    for (size_t i = 0; i < sj_len(l) && i < ST_AL_MAX; i++) {
        const sj *o = sj_at(l, i), *cs = sj_get(o, "canaux");
        char *key = texte(o, "key");
        entree *e = key ? entree_de(a, key, 0, nullptr) : nullptr;
        free(key);
        if (!e || e->usage) continue; /* clé en double : la première compte */
        e->usage = ++a->seq;
        e->level = texte(o, "level");
        e->message = texte(o, "message");
        e->ouverte = e->level && e->message;
        if (e->ouverte) e->reprise = now + delai_reprise(e->key);
        for (size_t k = 0; k < ST_AL_CANAUX; k++) {
            const sj *c = a->actifs & 1u << k ? sj_get(cs, NOMS[k]) : nullptr;
            if (c) lire_etat(a, &e->c[k], c, a->dest[k], now);
            if (e->c[k].p) haut = max64(haut, e->c[k].p->seq);
        }
        partager(e);
    }
    a->seq = max64(a->seq, haut);
    sj_free(root);
    return ST_AL_LU;
}
