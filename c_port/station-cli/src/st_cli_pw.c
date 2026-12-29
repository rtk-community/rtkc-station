/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* --reset-password : `reset_password_cli` de crates/station/src/lib.rs, `uiauth::read_masked`
 * et `uiauth::reset_local` (station-core/src/uiauth.rs) ; lot A, tranche 2, point 7. Le
 * mot de passe saisi ou tiré n'est gardé qu'en mémoire effacée (OPENSSL_cleanse).
 *
 * Écart voulu : avec sudo, le Rust reste root et refuse le dossier des secrets, qui appartient au
 * compte du service. Le C écrit alors sous l'identité de ce compte (as_owner) ; il refuse des secrets
 * qui ne sont pas au compte de la configuration, là où le Rust, à root, réussit. Écart voulu aussi :
 * sessions.json impossible à effacer, ou événement non inscrit, donne un avertissement ; le Rust échoue
 * après avoir changé le mot de passe, sans l'afficher, ou se tait. Tout est vérifié, avec le résultat du
 * Rust, par station-cli/banc/mot_de_passe_sudo.py ; les autres cas ne changent pas (banc/cli.py). */
#define _DEFAULT_SOURCE /* setgroups */
#define _POSIX_C_SOURCE 200809L
#include "cli_int.h"

#include <errno.h>
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <openssl/crypto.h>
#include <openssl/rand.h>

#include "station/st_etats.h"
#include "station/st_files.h"
#include "station/st_system.h"
#include "station/st_uiauth.h"
#include "../../station/src/st_util.h"

static void wipe(ge_ds *d)
{
    if (d->s) OPENSSL_cleanse(d->s, d->len);
    ge_ds_free(d);
}

/* `read_masked(prompt)` : 1 saisie (dans out), 0 rien (pas de terminal, ou ligne vide), -1 et e. */
static int read_masked(const char *prompt, ge_ds *out, st_err *e)
{
    if (!isatty(0)) return 0;
    fputs(prompt, stderr);
    fflush(stderr);
    struct termios old;
    bool saved = tcgetattr(0, &old) == 0;
    if (saved) {
        struct termios quiet = old;
        quiet.c_lflag &= ~(tcflag_t)ECHO;
        (void)tcsetattr(0, TCSANOW, &quiet);
    }
    int err = 0;
    for (;;) {
        char c;
        ssize_t k = read(0, &c, 1);
        if (k < 0 && errno == EINTR) continue;
        if (k < 0) {
            err = errno;
            break;
        }
        if (k == 0) break;
        ge_ds_ch(out, c);
        if (c == '\n') break;
    }
    if (saved) (void)tcsetattr(0, TCSANOW, &old);
    fputc('\n', stderr);
    if (err) {
        wipe(out);
        st_err_io(e, err);
        return -1;
    }
    if (!ge_utf8_valid(out->s ? out->s : "", out->len)) {
        wipe(out);
        st_err_set(e, "stream did not contain valid UTF-8");
        return -1;
    }
    while (out->len && (out->s[out->len - 1] == '\n' || out->s[out->len - 1] == '\r')) out->s[--out->len] = 0;
    return out->len ? 1 : 0;
}

static void err_secret(st_err *e, int r, const char *file)
{
    if (r == -EPERM)
        st_err_set(e, "dossier de secret d'un autre propriétaire");
    else if (r == -EFBIG)
        st_err_set(e, "secret trop long");
    else if (r == -EINVAL)
        st_err_set(e, "dossier de secret remplacé");
    else
        st_err_io(e, -r);
    if (file) st_err_context(e, "%s : écriture refusée", file);
}

/* Identité de root à reprendre après as_owner. */
typedef struct {
    bool changed;
    gid_t gid;
    gid_t *groups;
    int n;
} root_id;

static void back_to_root(root_id *k)
{
    /* Un échec laisse moins de droits, jamais plus : la suite de la commande le supporte. */
    if (k->changed && seteuid(0) == 0 && setegid(k->gid) == 0) (void)!setgroups((size_t)k->n, k->groups);
    free(k->groups);
    *k = (root_id){0};
}

/* Propriétaire d'un dossier, aucun lien suivi (st_ad_open) : 0, ou -errno. */
static int dir_owner(const char *path, struct stat *st)
{
    int fd = st_ad_open(path);
    if (fd < 0) return fd;
    int r = fstat(fd, st) != 0 ? -errno : 0;
    close(fd);
    return r;
}

/* En root seulement : prend l'identité (compte et groupe) du propriétaire du dossier des secrets de la
 * Station, ou du dossier de la configuration si celui-là reste à créer. Si les deux existent, à deux
 * comptes différents, et que la configuration n'est pas à root : -EPERM, car le compte de la
 * configuration ne pourrait pas lire le mot de passe écrit.
 * Un seul compte pour toute la commande : un `password_file` rangé chez un autre compte reste refusé par
 * st_files.c. Lancée par un autre compte que root, rien ne change. 0, ou -errno (ne rien écrire). */
static int as_owner(const char *base, root_id *k)
{
    *k = (root_id){0};
    if (geteuid() != 0) return 0;
    ge_ds sess = {0}, dir = {0};
    st_rs_join(&sess, base, ST_SESS_FILE);
    struct stat st, conf;
    int r = dir_owner(base[0] ? base : ".", &conf);
    if (!r) r = sess.s && st_rs_parent(sess.s, &dir) && dir.s ? dir_owner(dir.s, &st) : -EINVAL;
    ge_ds_free(&sess);
    ge_ds_free(&dir);
    if (r == -ENOENT) {
        st = conf;
        r = 0;
    }
    if (!r && conf.st_uid != 0 && conf.st_uid != st.st_uid) r = -EPERM;
    if (r || st.st_uid == 0) return r;
    k->gid = getegid();
    k->n = getgroups(0, nullptr);
    if (k->n < 0) return -errno;
    k->groups = calloc((size_t)k->n + 1, sizeof *k->groups);
    if (!k->groups) return -ENOMEM;
    k->n = getgroups(k->n, k->groups);
    if (k->n < 0) return -errno;
    k->changed = true;
    if (setgroups(0, nullptr) != 0 || setegid(st.st_gid) != 0 || seteuid(st.st_uid) != 0) return -errno;
    return 0;
}

/* `reset_local(api, base, chosen)` : 0 (*shown possédé si tiré), ou -1 et e. f : fichier du mot de passe
 * (`[api] password_file` ou le défaut). access : résultat de as_owner ; non nul, rien n'est écrit. */
static int reset_local(const char *f, const char *base, int access, const char *chosen, size_t cn,
                       ge_ds *shown, st_err *e)
{
    ge_ds gen = {0};
    if (!chosen) {
        uint8_t b[15];
        if (RAND_bytes(b, sizeof b) != 1) memset(b, 0, sizeof b);
        st_b64_encode(&gen, b, sizeof b, false);
        OPENSSL_cleanse(b, sizeof b);
        for (size_t i = 0; i < gen.len; i++)
            if (gen.s[i] == '+' || gen.s[i] == '/') gen.s[i] = 'x';
        chosen = gen.s ? gen.s : "";
        cn = gen.len;
    }
    ge_ds line = {0}, m = {0};
    if (!st_hash_password(chosen, cn, &line, &m)) {
        st_err_set(e, "%s", m.s ? m.s : "");
        ge_ds_free(&m);
        wipe(&gen);
        return -1;
    }
    ge_ds_free(&m);
    ge_ds file = {0};
    st_rs_join(&file, base, f);
    ge_ds_ch(&line, '\n');
    int r = access;
    bool premier = !r && st_login_premier_choix(file.s);
    if (!r) r = st_cf_replace_secret(file.s, line.s, line.len);
    if (!r && premier) st_acces_local_libre(base);
    wipe(&line);
    if (r < 0) {
        err_secret(e, r, file.s);
        ge_ds_free(&file);
        wipe(&gen);
        return -1;
    }
    ge_ds_free(&file);
    ge_ds sess = {0};
    st_rs_join(&sess, base, ST_SESS_FILE);
    r = st_cf_remove_secret(sess.s);
    /* Sans gravité : le service ne reprend que les sessions du mot de passe en place (st_sessions_load). */
    if (r < 0)
        fprintf(stderr, "attention : %s non effacé (%s) ; la relance déconnecte quand même les appareils\n", sess.s,
                r == -EINVAL ? "ce n'est pas un fichier ordinaire" : strerror(-r));
    ge_ds_free(&sess);
    st_log("warn", "station_core::uiauth",
           "connexion : mot de passe réinitialisé sur la machine, tous les appareils déconnectés");
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ge_ds at = {0};
    st_rfc3339(&at, ts.tv_sec, (uint32_t)ts.tv_nsec);
    if (!st_etats_record_event_at(
            base, "securite", "warn", "Mot de passe réinitialisé sur la machine",
            "commande rtkc-station --reset-password ; tous les appareils sont déconnectés", "mot de passe oublié",
            "si personne ne l'a fait, quelqu'un a la main sur la machine elle-même (SSH, console) : changez ses accès",
            (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000, at.s ? at.s : ""))
        fprintf(stderr, "attention : événement non inscrit, %s ne peut pas être écrit\n", ST_ETATS_FILE);
    ge_ds_free(&at);
    *shown = gen;
    return 0;
}

/* `systemctl try-restart rtkc-station.service` : vrai si lancé et réussi. */
static bool try_restart(void)
{
    fflush(nullptr);
    pid_t p = fork();
    if (p < 0) return false;
    if (p == 0) {
        execlp("systemctl", "systemctl", "try-restart", "rtkc-station.service", (char *)nullptr);
        _exit(127);
    }
    int st;
    while (waitpid(p, &st, 0) < 0)
        if (errno != EINTR) return false;
    /* Command::status : binaire absent = erreur (comme le code 127 de l'enfant ici). */
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

/* station.toml absent (absence certaine) et secrets/ui-password présent. */
static bool seul_reste(const char *config, const char *base)
{
    struct stat sb;
    if (lstat(config, &sb) == 0 || errno != ENOENT) return false;
    ge_ds f = {0};
    st_rs_join(&f, base, ST_UI_SECRET_FILE);
    bool la = f.s && !f.oom && lstat(f.s, &sb) == 0;
    ge_ds_free(&f);
    return la;
}

int st_cli_reset_password(const char *config, st_err *e)
{
    ge_ds base = {0};
    if (!st_rs_parent(config, &base)) ge_ds_cat(&base, ".");
    ge_ds_catn(&base, "", 0);
    st_config c;
    /* station.toml perdu mais mot de passe présent : l'assistant le demande, il doit pouvoir être remplacé. */
    bool lue = !seul_reste(config, base.s);
    if (lue && config_load_cli(config, &c, e)) {
        ge_ds_free(&base);
        return -1;
    }
    ge_ds p = {0}, again = {0}, shown = {0};
    int rc = -1;
    int r = read_masked("Nouveau mot de passe de la station (8 caractères au moins ; vide = généré) : ", &p, e);
    if (r < 0) goto out;
    if (r == 1) {
        if (read_masked("Encore une fois : ", &again, e) < 0) goto out;
        if (again.len != p.len || (p.len && memcmp(again.s, p.s, p.len))) {
            st_err_set(e, "les deux saisies diffèrent : rien n'a changé");
            goto out;
        }
    }
    root_id root;
    int access = as_owner(base.s, &root);
    const char *f = lue && c.api_password_file ? c.api_password_file : ST_UI_SECRET_FILE;
    int done = reset_local(f, base.s, access, r == 1 ? p.s : nullptr, p.len, &shown, e);
    back_to_root(&root);
    if (done) goto out;
    if (shown.s) {
        printf("nouveau mot de passe de la station : %s\n", shown.s);
        printf("(affiché une seule fois : notez-le, puis changez-le dans Système › Machine)\n");
    } else {
        printf("mot de passe de la station remplacé\n");
    }
    if (try_restart())
        printf("service relancé : tous les appareils sont déconnectés\n");
    else {
        printf("relancer le service (sudo systemctl restart rtkc-station) : tous les appareils seront "
               "déconnectés\n");
        printf("dans un conteneur : docker restart <conteneur>, depuis l'hôte\n");
    }
    rc = 0;
out:
    wipe(&p);
    wipe(&again);
    wipe(&shown);
    ge_ds_free(&base);
    if (lue) st_config_free(&c);
    return rc;
}
