/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* Téléchargement des données précises (include/station/st_produits.h), sur la boucle de la Station. Seul
 * l'enregistrement sur la carte (fsync) se fait dans un fil à part : il peut durer, et la diffusion ne doit
 * pas l'attendre. */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include <event2/event.h>
#include <openssl/evp.h>

#include "gnss_engine/ge_time.h"
#include "station/st_calcul.h"
#include "station/st_files.h"
#include "station/st_netc.h"
#include "station/st_produits.h"
#include "station/st_url.h"
#include "../../station/src/st_util.h"

#define TAILLE_MAX ((uint64_t)64 << 20) /* rapide, non compressé : environ 25 Mo pour les horloges */
#define ATTENTE_ILLISIBLE_S 86400
#define URL_MAX 1024

/* ==== Noms, adresses, dates =================================================================== */
bool st_prod_nom(st_prod_quoi q, int64_t jour, bool final, char out[ST_PROD_NOM + 1])
{
    static const char *const FIN[ST_PROD_LOT] = {
        [ST_PROD_ORBITES] = "05M_ORB.SP3", [ST_PROD_BIAIS] = "01D_OSB.BIA", [ST_PROD_HORLOGES] = "30S_CLK.CLK"};
    int64_t a, premier, v;
    uint32_t m, d;
    out[0] = '\0';
    if ((unsigned)q >= ST_PROD_LOT || jour < 0 || jour > 100000) return false;
    ge_civil_from_days(jour, &a, &m, &d);
    if (!st_prep_jour((int)a, m, d, &v) || !st_prep_jour((int)a, 1, 1, &premier)) return false;
    int n = snprintf(out, ST_PROD_NOM + 1, "COD0OPS%s_%04d%03d0000_01D_%s", final ? "FIN" : "RAP", (int)a, (int)(jour - premier + 1), FIN[q]);
    return n > 0 && n <= ST_PROD_NOM;
}

bool st_prod_adresse(const char *base, st_prod_quoi q, int64_t jour, bool final, bool gz, char out[ST_PROD_ADRESSE + 1])
{
    char nom[ST_PROD_NOM + 1], annee[8] = "";
    out[0] = '\0';
    if (!st_prod_nom(q, jour, final, nom)) return false;
    /* L'année est dans le nom : « COD0OPSFIN_aaaa… ». */
    if (final) snprintf(annee, sizeof annee, "%.4s/", nom + 11);
    int n = snprintf(out, ST_PROD_ADRESSE + 1, "%s%s%s%s", base ? base : ST_PROD_CODE, annee, nom, gz ? ".gz" : "");
    return n > 0 && n <= ST_PROD_ADRESSE;
}

bool st_prod_date_http(const char *s, int64_t *ms)
{
    static const char MOIS[] = "JanFebMarAprMayJunJulAugSepOctNovDec", JOURS[] = "SunMonTueWedThuFriSat";
    static const char FORME[] = "@@@, 00 @@@ 0000 00:00:00 GMT";
    if (!s || strlen(s) != sizeof FORME - 1) return false;
    for (size_t k = 0; FORME[k]; k++) {
        bool ok = FORME[k] == '0' ? s[k] >= '0' && s[k] <= '9'
                  : FORME[k] == '@' ? (s[k] | 32) >= 'a' && (s[k] | 32) <= 'z'
                                    : s[k] == FORME[k];
        if (!ok) return false;
    }
#define N2(i) ((unsigned)(s[i] - '0') * 10 + (unsigned)(s[(i) + 1] - '0'))
    unsigned mois = 0, semaine = 7, h = N2(17), mn = N2(20), sec = N2(23);
    for (unsigned k = 0; k < 12; k++)
        if (!memcmp(s + 8, MOIS + 3 * k, 3)) mois = k + 1;
    for (unsigned k = 0; k < 7; k++)
        if (!memcmp(s, JOURS + 3 * k, 3)) semaine = k;
    int64_t j;
    if (!mois || h > 23 || mn > 59 || sec > 60 || !st_prep_jour((int)(N2(12) * 100 + N2(14)), mois, N2(5), &j)) return false;
#undef N2
    if ((unsigned)((j + 4) % 7) != semaine) return false; /* le 1er janvier 1970 était un jeudi */
    *ms = (((j * 24 + h) * 60 + mn) * 60 + sec) * 1000;
    return true;
}

bool st_prod_redirection(const char *de, const char *location, char *out, size_t cap)
{
    ge_ds c = {0};
    st_url u;
    bool ok = true;
    if (location[0] == '/' && location[1] == '/') {
        st_ds_printf(&c, "https:%s", location);
    } else if (location[0] == '/') {
        ok = st_url_parse(de, strlen(de), &u) == ST_URL_OK;
        if (ok) {
            ge_ds_catn(&c, u.ser.s, u.path_start);
            ge_ds_cat(&c, location);
            st_url_free(&u);
        }
    } else {
        ge_ds_cat(&c, location);
    }
    ok = ok && !c.oom && c.s && ge_utf8_valid(c.s, c.len) && st_url_parse(c.s, c.len, &u) == ST_URL_OK;
    ge_ds_free(&c);
    if (!ok) return false;
    ge_sv hote, secret;
    ok = ge_sv_eq(st_url_scheme(&u), "https") && st_url_host_str(&u, &hote) && hote.n > 0 && st_url_username(&u).n == 0 &&
         !st_url_password(&u, &secret) && u.ser.len < cap;
    if (ok) {
        memcpy(out, u.ser.s, u.ser.len);
        out[u.ser.len] = '\0';
    }
    st_url_free(&u);
    return ok;
}

bool st_prod_meme_lot(const st_prod_fichier f[ST_PROD_LOT])
{
    int64_t min = f[0].date_ms, max = f[0].date_ms;
    for (size_t k = 0; k < ST_PROD_LOT; k++) {
        if (!f[k].nom[0] || f[k].date_ms <= 0) return false;
        if (f[k].date_ms < min) min = f[k].date_ms;
        if (f[k].date_ms > max) max = f[k].date_ms;
    }
    return max - min < ST_PROD_LOT_ECART_MS;
}

bool st_prod_place_ok(uint64_t libres, uint64_t total)
{
    return libres >= ST_PROD_PLACE_LIBRE && libres <= total && (total - libres) / 100 < total / 100 * ST_PROD_PLACE_PCT / 100;
}

/* ==== Enregistrement hors de la boucle ======================================================== */
/* Partagé entre la boucle et son fil : le dernier des deux qui le quitte le libère (`mu`). */
typedef struct {
    int fd, avis;
    int err;
    bool fini, quitte;
} garde;

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;

static void garde_liberer(garde *g)
{
    close(g->fd);
    close(g->avis);
    free(g);
}

static void *garde_fil(void *arg)
{
    garde *g = arg;
    int e = fsync(g->fd) ? errno : 0;
    uint64_t un = 1;
    pthread_mutex_lock(&mu);
    g->err = e;
    g->fini = true;
    bool a_moi = g->quitte;
    if (!a_moi) {
        ssize_t k;
        do k = write(g->avis, &un, sizeof un);
        while (k < 0 && errno == EINTR);
    }
    pthread_mutex_unlock(&mu);
    if (a_moi) garde_liberer(g);
    return nullptr;
}

/* Prend `fd`, même en cas d'échec. */
static garde *garde_lancer(int fd)
{
    garde *g = calloc(1, sizeof *g);
    int avis = g ? eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK) : -1;
    if (avis < 0) {
        free(g);
        close(fd);
        return nullptr;
    }
    g->fd = fd;
    g->avis = avis;
    /* Les signaux restent à la boucle. */
    sigset_t tous, avant;
    sigfillset(&tous);
    pthread_sigmask(SIG_SETMASK, &tous, &avant);
    pthread_t th;
    int k = pthread_create(&th, nullptr, garde_fil, g);
    pthread_sigmask(SIG_SETMASK, &avant, nullptr);
    if (k != 0) {
        garde_liberer(g);
        return nullptr;
    }
    pthread_detach(th);
    return g;
}

/* La boucle n'en a plus besoin ; rend l'erreur si l'enregistrement est fini. */
static int garde_quitter(garde *g)
{
    pthread_mutex_lock(&mu);
    bool fini = g->fini;
    int e = g->err;
    g->quitte = true;
    pthread_mutex_unlock(&mu);
    if (fini) garde_liberer(g);
    return e;
}

/* ==== Une demande ============================================================================= */
struct st_prod {
    struct event_base *base;
    char *dossier;
    st_prod_essai o;
    char *code, *table_url;
    struct event *fin_ev, *garde_ev;

    bool en_cours, table, rotation, final;
    int64_t jour;
    st_prod_cb cb;
    void *ctx;
    st_prod_fin fin;

    int dossier_fd, travail;     /* ouverts pendant une demande */
    unsigned i;                  /* fichier du lot */
    bool autre_forme;            /* « .gz » ou non : la seconde forme, après un 404 */
    bool fichier_repris, lot_repris;
    unsigned sauts;
    char nom[ST_PROD_NOM + 1], adresse[ST_PROD_ADRESSE + 1], part[ST_PROD_NOM + 8];
    char url[URL_MAX];
    int fd;
    EVP_MD_CTX *sha;
    uint64_t recus;
    int ecriture;                /* errno d'une écriture ratée */
    st_prod_fichier *f;
    void *appel;
    garde *g;
};

static void fichier_lancer(st_prod *p);

static int64_t maintenant_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* Abandonne le fichier en cours, quel que soit l'endroit où il en est. */
static void fichier_lacher(st_prod *p)
{
    st_http_annuler(p->appel);
    p->appel = nullptr;
    if (p->garde_ev) {
        event_free(p->garde_ev);
        p->garde_ev = nullptr;
    }
    if (p->g) (void)garde_quitter(p->g);
    p->g = nullptr;
    if (p->fd >= 0) close(p->fd);
    p->fd = -1;
    if (p->part[0]) (void)unlinkat(p->travail, p->part, 0);
    p->part[0] = '\0';
}

/* Retire les fichiers déjà reçus de cette demande. */
static void lot_retirer(st_prod *p)
{
    for (size_t k = 0; k < ST_PROD_LOT; k++) {
        if (p->fin.f[k].nom[0]) (void)unlinkat(p->travail, p->fin.f[k].nom, 0);
        p->fin.f[k] = (st_prod_fichier){0};
    }
    p->fin.antennes = (st_prod_fichier){0};
    if (p->fin.erp.nom[0]) (void)unlinkat(p->travail, p->fin.erp.nom, 0);
    p->fin.erp = (st_prod_fichier){0};
}

static void demande_fermer(st_prod *p)
{
    if (p->travail >= 0) close(p->travail);
    if (p->dossier_fd >= 0) close(p->dossier_fd);
    p->travail = p->dossier_fd = -1;
    p->en_cours = false;
}

/* Le rappel part de la boucle, jamais d'ici. */
static void finir(st_prod *p, st_prod_issue issue)
{
    fichier_lacher(p);
    if (issue != ST_PROD_OK) lot_retirer(p);
    p->fin.issue = issue;
    p->fin.table = p->table;
    p->fin.rotation = p->rotation;
    event_active(p->fin_ev, 0, 0);
}

static void fin_rappel(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_prod *p = arg;
    if (!p->en_cours) return;
    st_prod_fin fin = p->fin;
    st_prod_cb cb = p->cb;
    void *ctx = p->ctx;
    demande_fermer(p);
    cb(ctx, &fin); /* peut relancer, ou libérer p */
}

static st_prod_issue issue_ecriture(int e) { return e == ENOSPC || e == EDQUOT ? ST_PROD_SANS_PLACE : ST_PROD_DISQUE; }

static bool place_de(void *arg, uint64_t *libres, uint64_t *total)
{
    struct statvfs s;
    if (fstatvfs(((st_prod *)arg)->travail, &s) != 0) return false;
    return !ckd_mul(libres, (uint64_t)s.f_bavail, (uint64_t)s.f_frsize) && !ckd_mul(total, (uint64_t)s.f_blocks, (uint64_t)s.f_frsize);
}

/* Un nouvel essai du même fichier, une seule fois. */
static void abime(st_prod *p)
{
    if (p->fichier_repris) {
        finir(p, ST_PROD_ABIME);
        return;
    }
    p->fichier_repris = true;
    fichier_lacher(p);
    fichier_lancer(p);
}

static void fichier_suivant(st_prod *p)
{
    p->autre_forme = p->fichier_repris = false;
    bool seul = p->table || p->rotation;
    if (!seul && ++p->i < ST_PROD_LOT) {
        fichier_lancer(p);
    } else if (seul || st_prod_meme_lot(p->fin.f)) {
        finir(p, ST_PROD_OK);
    } else if (p->lot_repris) {
        finir(p, ST_PROD_MELANGE);
    } else {
        p->lot_repris = true;
        lot_retirer(p);
        p->i = 0;
        fichier_lancer(p);
    }
}

/* Enregistré : le fichier prend son nom. */
static void garde_rappel(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_prod *p = arg;
    int e = garde_quitter(p->g);
    p->g = nullptr;
    event_free(p->garde_ev);
    p->garde_ev = nullptr;
    if (!e && renameat(p->travail, p->part, p->table ? p->dossier_fd : p->travail, p->f->nom) != 0) e = errno;
    if (e) {
        p->f->nom[0] = '\0';
        finir(p, issue_ecriture(e));
        return;
    }
    p->part[0] = '\0';
    fichier_suivant(p);
}

static bool empreinte(st_prod *p, char out[65])
{
    unsigned char h[EVP_MAX_MD_SIZE];
    unsigned n = 0;
    if (EVP_DigestFinal_ex(p->sha, h, &n) != 1 || n != 32) return false;
    for (unsigned k = 0; k < 32; k++) snprintf(out + 2 * k, 3, "%02x", h[k]);
    return true;
}

static bool page_web(const char *type) { return type && (!strncasecmp(type, "text/html", 9) || !strncasecmp(type, "application/xhtml", 17)); }

static void fichier_recu(st_prod *p, const st_http_result *r)
{
    st_prod_fichier f = {.taille = p->recus, .recu_ms = maintenant_ms()};
    if (r->last_modified && !st_prod_date_http(r->last_modified, &f.date_ms)) f.date_ms = 0;
    memcpy(f.nom, p->nom, sizeof f.nom);
    memcpy(f.adresse, p->adresse, sizeof f.adresse);
    if (!empreinte(p, f.sha256)) {
        finir(p, ST_PROD_INTERNE);
        return;
    }
    *p->f = f;
    int fd = p->fd;
    p->fd = -1;
    p->g = garde_lancer(fd);
    p->garde_ev = p->g ? event_new(p->base, p->g->avis, EV_READ, garde_rappel, p) : nullptr;
    if (!p->garde_ev || event_add(p->garde_ev, nullptr) != 0) {
        p->f->nom[0] = '\0';
        finir(p, ST_PROD_INTERNE);
    }
}

/* Attente demandée par le serveur : secondes, ou date. */
static void attente(st_prod *p, const st_http_result *r)
{
    p->fin.attendre = r->has_retry_after || r->retry_after_bad;
    p->fin.attendre_s = 0;
    if (r->has_retry_after) {
        p->fin.attendre_s = r->retry_after;
    } else if (r->retry_after_bad) {
        int64_t t, m = maintenant_ms();
        if (!r->retry_after_texte || !st_prod_date_http(r->retry_after_texte, &t))
            p->fin.attendre_s = ATTENTE_ILLISIBLE_S;
        else if (t > m)
            p->fin.attendre_s = (uint64_t)((t - m) / 1000 + 1);
    }
}

static bool requete(st_prod *p);

static void reponse(void *ctx, st_http_result *r)
{
    st_prod *p = ctx;
    p->fin.statut = r->status;
    if (r->kind == ST_HTTP_OK) {
        if (r->status != 200) finir(p, ST_PROD_SERVEUR);
        else if (p->ecriture) finir(p, issue_ecriture(p->ecriture));
        else if (r->too_large) finir(p, ST_PROD_TROP_GROS);
        else if (r->timed_out) finir(p, ST_PROD_RESEAU);
        else if (!r->body_ok || !p->recus || page_web(r->content_type)) abime(p);
        else fichier_recu(p, r);
        return;
    }
    if (r->kind != ST_HTTP_STATUS) {
        finir(p, ST_PROD_RESEAU);
        return;
    }
    int s = r->status;
    if ((s == 301 || s == 302 || s == 303 || s == 307 || s == 308) && r->location) {
        char suite[URL_MAX];
        if (p->sauts >= ST_PROD_REDIRECTIONS) {
            finir(p, ST_PROD_SERVEUR);
        } else if (!st_prod_redirection(p->url, r->location, suite, sizeof suite)) {
            finir(p, ST_PROD_REDIRIGE);
        } else {
            p->sauts++;
            memcpy(p->url, suite, sizeof p->url);
            if (!requete(p)) finir(p, ST_PROD_INTERNE);
        }
        return;
    }
    if (s == 404) {
        /* Une seule forme de la table est demandée : l'autre pèse huit fois plus. */
        if (p->table || p->autre_forme) {
            finir(p, ST_PROD_ABSENT);
            return;
        }
        p->autre_forme = true;
        fichier_lacher(p);
        fichier_lancer(p);
        return;
    }
    attente(p, r);
    finir(p, s == 403 || s == 429 ? ST_PROD_REFUSE : ST_PROD_SERVEUR);
}

static bool recevoir(void *arg, const uint8_t *d, size_t n)
{
    st_prod *p = arg;
    if (EVP_DigestUpdate(p->sha, d, n) != 1) p->ecriture = ENOMEM;
    for (size_t k = 0; !p->ecriture && k < n;) {
        ssize_t w = write(p->fd, d + k, n - k);
        if (w > 0) k += (size_t)w;
        else if (w == 0) p->ecriture = EIO;
        else if (errno != EINTR) p->ecriture = errno;
    }
    p->recus += n;
    return !p->ecriture;
}

static bool requete(st_prod *p)
{
    /* Sans version : le serveur n'a pas à la connaître. */
    static const st_kv CLIENT[] = {{"user-agent", "RTKC-Station"}};
    st_http_req rq = {.method = "GET",
                      .url = p->url,
                      .h = CLIENT,
                      .nh = 1,
                      .accept_any = true,
                      .no_user_agent = true,
                      .idle_s = p->o.sans_progres_s,
                      .timeout_s = p->o.delai_s,
                      .tls_ctx = p->o.tls_ctx,
                      .limit = (size_t)p->o.taille_max,
                      .sink = recevoir,
                      .sink_arg = p,
                      .debit_max = p->o.debit,
                      .appel = &p->appel};
    return st_http_request(p->base, &rq, reponse, p);
}

/* Adresse, fichier « .part » et première requête du fichier en cours. */
static void fichier_lancer(st_prod *p)
{
    uint64_t libres, total;
    bool ok;
    if (p->table) {
        ok = snprintf(p->nom, sizeof p->nom, "%s", ST_PROD_TABLE) > 0 &&
             (size_t)snprintf(p->adresse, sizeof p->adresse, "%s", p->table_url) < sizeof p->adresse;
        p->f = &p->fin.antennes;
    } else if (p->rotation) {
        int64_t an, premier, v;
        uint32_t m, d;
        bool gz = p->final != p->autre_forme;
        ge_civil_from_days(p->jour, &an, &m, &d);
        ok = st_prep_jour((int)an, m, d, &v) && st_prep_jour((int)an, 1, 1, &premier) &&
             snprintf(p->nom, sizeof p->nom, "COD0OPS%s_%04d%03d0000_01D_01D_ERP.ERP%s", p->final ? "FIN" : "RAP", (int)an,
                      (int)(p->jour - premier + 1), gz ? ".gz" : "") > 0;
        char annee[8] = "";
        if (p->final) snprintf(annee, sizeof annee, "%04d/", (int)an);
        ok = ok && (size_t)snprintf(p->adresse, sizeof p->adresse, "%s%s%s", p->code, annee, p->nom) < sizeof p->adresse;
        p->f = &p->fin.erp;
    } else {
        /* Rapides : sans « .gz » d'abord ; finals : avec. */
        bool gz = p->final != p->autre_forme;
        ok = st_prod_adresse(p->code, (st_prod_quoi)p->i, p->jour, p->final, gz, p->adresse) &&
             st_prod_nom((st_prod_quoi)p->i, p->jour, p->final, p->nom) && strlen(p->nom) + 3 <= ST_PROD_NOM;
        if (ok && gz) strcat(p->nom, ".gz");
        p->f = &p->fin.f[p->i];
    }
    if (!ok) {
        finir(p, ST_PROD_INTERNE);
        return;
    }
    snprintf(p->url, sizeof p->url, "%s", p->adresse);
    p->sauts = 0;
    p->recus = 0;
    p->ecriture = 0;
    if (!p->o.place(p->o.place_arg, &libres, &total)) {
        finir(p, ST_PROD_DISQUE);
        return;
    }
    if (!st_prod_place_ok(libres, total)) {
        finir(p, ST_PROD_SANS_PLACE);
        return;
    }
    char part[sizeof p->part];
    snprintf(part, sizeof part, "%s.part", p->nom);
    (void)unlinkat(p->travail, part, 0);
    p->fd = openat(p->travail, part, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (p->fd < 0) {
        finir(p, issue_ecriture(errno));
        return;
    }
    memcpy(p->part, part, sizeof p->part);
    if (EVP_DigestInit_ex(p->sha, EVP_sha256(), nullptr) != 1 || !requete(p)) finir(p, ST_PROD_INTERNE);
}

/* ==== Appels ================================================================================== */
st_prod *st_prod_new(struct event_base *base, const char *dossier, const st_prod_essai *essai)
{
    st_prod *p = calloc(1, sizeof *p);
    if (!p) return nullptr;
    p->base = base;
    p->fd = p->travail = p->dossier_fd = -1;
    if (essai) p->o = *essai;
    if (!p->o.debit) p->o.debit = ST_PROD_DEBIT;
    if (!p->o.delai_s) p->o.delai_s = ST_PROD_DELAI_S;
    if (!p->o.sans_progres_s) p->o.sans_progres_s = ST_PROD_SANS_PROGRES_S;
    if (!p->o.taille_max) p->o.taille_max = TAILLE_MAX;
    if (!p->o.place) {
        p->o.place = place_de;
        p->o.place_arg = p;
    }
    p->dossier = st_strdup(dossier);
    p->code = st_strdup(p->o.code ? p->o.code : ST_PROD_CODE);
    p->table_url = st_strdup(p->o.table ? p->o.table : ST_PROD_TABLE_ADRESSE);
    p->fin_ev = event_new(base, -1, 0, fin_rappel, p);
    p->sha = EVP_MD_CTX_new();
    if (p->dossier && p->code && p->table_url && p->fin_ev && p->sha && !strncmp(p->code, "https://", 8) &&
        !strncmp(p->table_url, "https://", 8))
        return p;
    st_prod_free(p);
    return nullptr;
}

void st_prod_free(st_prod *p)
{
    if (!p) return;
    st_prod_arreter(p);
    if (p->fin_ev) event_free(p->fin_ev);
    EVP_MD_CTX_free(p->sha);
    free(p->dossier);
    free(p->code);
    free(p->table_url);
    free(p);
}

static bool lancer(st_prod *p, bool table, bool rotation, int64_t jour, bool final, st_prod_cb cb, void *ctx)
{
    char nom[ST_PROD_NOM + 1];
    if (p->en_cours || (!table && !st_prod_nom(ST_PROD_ORBITES, jour, final, nom))) return false;
    p->en_cours = true;
    p->table = table;
    p->rotation = rotation;
    p->jour = jour;
    p->final = final;
    p->cb = cb;
    p->ctx = ctx;
    p->fin = (st_prod_fin){0};
    p->i = 0;
    p->autre_forme = p->fichier_repris = p->lot_repris = false;
    p->dossier_fd = st_ad_open(p->dossier);
    p->travail = p->dossier_fd >= 0 ? st_ad_child(p->dossier_fd, ST_PROD_TRAVAIL) : -1;
    if (p->travail < 0)
        finir(p, ST_PROD_DISQUE);
    else
        fichier_lancer(p);
    return true;
}

bool st_prod_lancer_lot(st_prod *p, int64_t jour, bool final, st_prod_cb cb, void *ctx) { return lancer(p, false, false, jour, final, cb, ctx); }
bool st_prod_lancer_table(st_prod *p, st_prod_cb cb, void *ctx) { return lancer(p, true, false, 0, false, cb, ctx); }
bool st_prod_lancer_rotation(st_prod *p, int64_t jour, bool final, st_prod_cb cb, void *ctx) { return lancer(p, false, true, jour, final, cb, ctx); }

void st_prod_arreter(st_prod *p)
{
    if (!p->en_cours) return;
    fichier_lacher(p);
    lot_retirer(p);
    event_del(p->fin_ev);
    demande_fermer(p);
}

void st_prod_avancement(const st_prod *p, st_prod_avance *a)
{
    *a = (st_prod_avance){.en_cours = p->en_cours, .table = p->en_cours && p->table};
    if (!p->en_cours) return;
    a->total = p->table || p->rotation ? 1 : ST_PROD_LOT;
    a->n = p->table || p->rotation || p->i >= ST_PROD_LOT ? a->total : p->i + 1;
    a->recus = p->recus;
}
