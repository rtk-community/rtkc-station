/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/rxlogin.rs : voir include/station/st_rxlogin.h. */
#define _POSIX_C_SOURCE 200809L
#include "station/st_rxlogin.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/crypto.h>

#include "sm_util.h"
#include "../../station/src/st_util.h"

static const char MASK[] = "********";

/* Un champ de commande Septentrio : ni virgule, ni espace en bord, ni caractère de contrôle. */
static bool field_ok(ge_sv s)
{
    if (s.n == 0 || s.n > 64) return false;
    ge_sv t = ge_sv_trim(s);
    if (t.n != s.n) return false;
    size_t i = 0;
    while (i < s.n) {
        uint32_t cp;
        size_t k;
        if (!ge_sv_first_char(ge_sv_of(s.p + i, s.n - i), &cp, &k)) return false;
        if (cp == ',' || cp < 0x20 || (cp >= 0x7f && cp <= 0x9f)) return false;
        i += k;
    }
    return true;
}

static void wipe(char *s)
{
    if (s) OPENSSL_cleanse(s, strlen(s));
    free(s);
}

void st_rxlogin_free(st_rxlogin *l)
{
    if (!l) return;
    wipe(l->user);
    wipe(l->password);
    *l = (st_rxlogin){0};
}

bool st_rxlogin_new(st_rxlogin *l, const char *user, size_t un, const char *pw, size_t pn, ge_ds *err)
{
    *l = (st_rxlogin){0};
    if (!field_ok(ge_sv_of(user, un)) || !field_ok(ge_sv_of(pw, pn))) {
        if (err) ge_ds_cat(err, "identifiant du récepteur invalide (vide, trop long, virgule ou fin de ligne)");
        return false;
    }
    l->user = st_strndup(user, un);
    l->password = st_strndup(pw, pn);
    if (!l->user || !l->password) {
        st_rxlogin_free(l);
        if (err) ge_ds_cat(err, "mémoire épuisée");
        return false;
    }
    return true;
}

void st_rxlogin_command_line(const st_rxlogin *l, ge_ds *d) { st_ds_printf(d, "login, %s, %s", l->user, l->password); }
void st_rxlogin_label(const st_rxlogin *l, ge_ds *d) { st_ds_printf(d, "login, %s, %s", l->user, MASK); }
void st_rxlogin_file_text(const st_rxlogin *l, ge_ds *d) { st_ds_printf(d, "%s\n%s\n", l->user, l->password); }

void st_rxlogin_mask(const st_rxlogin *l, const char *text, size_t n, ge_ds *d)
{
    sm_replace(d, text, n, l->password, strlen(l->password), MASK);
}

static bool ieq(ge_sv a, const char *lit) { return ge_sv_eq_ignore_ascii_case(a, ge_sv_cstr(lit)); }

bool st_rxlogin_from_command_file(st_rxlogin *l, const char *text, size_t n)
{
    ge_lines it;
    ge_lines_init(&it, text, n);
    ge_sv line;
    while (ge_lines_next(&it, &line)) {
        ge_sv t = ge_sv_trim(line);
        /* split(',') puis trim de chaque morceau */
        ge_sv f[3];
        size_t nf = 0, a = 0;
        for (size_t i = 0; i <= t.n && nf < 3; i++) {
            if (i == t.n || t.p[i] == ',') {
                f[nf++] = ge_sv_trim(ge_sv_of(t.p + a, i - a));
                a = i + 1;
            }
        }
        if (!ieq(f[0], "login") && !ieq(f[0], "lgi")) continue;
        if (nf < 3) continue;
        if (st_rxlogin_new(l, f[1].p, f[1].n, f[2].p, f[2].n, nullptr)) return true;
    }
    return false;
}

bool st_rxlogin_parse(st_rxlogin *l, const char *text, size_t n, ge_ds *err)
{
    if (st_rxlogin_from_command_file(l, text, n)) return true;
    ge_lines it;
    ge_lines_init(&it, text, n);
    ge_sv line, got[3];
    size_t k = 0;
    while (k < 3 && ge_lines_next(&it, &line)) {
        ge_sv t = ge_sv_trim_end(line);
        if (t.n) got[k++] = t;
    }
    if (k == 2) {
        ge_sv u = ge_sv_trim(got[0]);
        return st_rxlogin_new(l, u.p, u.n, got[1].p, got[1].n, err);
    }
    *l = (st_rxlogin){0};
    ge_ds_cat(err, "identifiant du récepteur : deux lignes attendues (utilisateur, mot de passe)");
    return false;
}

int st_rxlogin_load(st_rxlogin *l, const char *config_dir, ge_ds *err)
{
    *l = (st_rxlogin){0};
    ge_ds p = {0};
    /* `config_dir.join("secrets")` : un dossier vide donne un chemin relatif (jamais « /secrets »). */
    st_ds_printf(&p, "%s%ssecrets/%s", config_dir, config_dir[0] && config_dir[strlen(config_dir) - 1] != '/' ? "/" : "", ST_RXLOGIN_FILE);
    if (!p.s) return -1;
    struct stat st;
    if (stat(p.s, &st) != 0) { /* Path::exists : faux sur toute erreur */
        ge_ds_free(&p);
        return 0;
    }
    unsigned mode = (unsigned)st.st_mode & 0777u;
    if (mode & 077u) {
        st_ds_printf(err, "%s est lisible par d'autres comptes (mode %o) : chmod 600", p.s, mode);
        ge_ds_free(&p);
        return -1;
    }
    ge_ds text = {0};
    int e = sm_read_to_string(p.s, &text);
    if (e) {
        st_ds_printf(err, "lecture de %s: ", p.s);
        sm_io_text(err, e);
        ge_ds_free(&p);
        return -1;
    }
    ge_ds why = {0};
    bool ok = st_rxlogin_parse(l, text.s ? text.s : "", text.len, &why);
    if (!ok) st_ds_printf(err, "%s: %s", p.s, why.s ? why.s : "");
    if (text.s) OPENSSL_cleanse(text.s, text.len);
    ge_ds_free(&text);
    ge_ds_free(&why);
    ge_ds_free(&p);
    return ok ? 1 : -1;
}

bool st_rxlogin_save(const st_rxlogin *l, const char *config_dir, ge_ds *path, ge_ds *err)
{
    ge_ds dir = {0}, p = {0}, tmp = {0}, body = {0};
    st_ds_printf(&dir, "%s%ssecrets", config_dir, config_dir[0] && config_dir[strlen(config_dir) - 1] != '/' ? "/" : "");
    st_ds_printf(&p, "%s/%s", dir.s, ST_RXLOGIN_FILE);
    st_ds_printf(&tmp, "%s/.%s.tmp", dir.s, ST_RXLOGIN_FILE);
    bool ok = false;
    int e = sm_create_dir_all(dir.s);
    if (!e && chmod(dir.s, 0700) != 0) e = errno;
    int fd = -1;
    if (!e) {
        /* Écart voulu (sécurité) : le Rust ouvre le nom temporaire avec create + truncate et suit
         * un lien symbolique posé là, ou garde le mode d'un reste plus ouvert que 0600. Le C retire
         * le reste puis crée le fichier neuf (O_EXCL, O_NOFOLLOW), directement en 0600. */
        if (unlink(tmp.s) != 0 && errno != ENOENT) e = errno;
        if (!e) {
            fd = open(tmp.s, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
            if (fd < 0) e = errno;
        }
    }
    if (!e) {
        st_rxlogin_file_text(l, &body);
        e = sm_write_all(fd, body.s, body.len);
    }
    if (fd >= 0) close(fd);
    if (!e && rename(tmp.s, p.s) != 0) e = errno;
    if (e) {
        sm_io_text(err, e);
    } else {
        ge_ds_cat(path, p.s);
        ok = true;
    }
    if (body.s) OPENSSL_cleanse(body.s, body.len);
    ge_ds_free(&body);
    ge_ds_free(&dir);
    ge_ds_free(&p);
    ge_ds_free(&tmp);
    return ok;
}

static bool login_word(const char *s, size_t n)
{
    /* sur le texte mis en minuscules ASCII */
    ge_sv r = ge_sv_trim_start(ge_sv_of(s, n));
    return (r.n >= 5 && ge_sv_eq_ignore_ascii_case(ge_sv_of(r.p, 5), ge_sv_cstr("login"))) ||
           (r.n >= 3 && ge_sv_eq_ignore_ascii_case(ge_sv_of(r.p, 3), ge_sv_cstr("lgi")));
}

int st_rxlogin_reply(const st_rxlogin *l, const char *rx, size_t n, ge_ds *why)
{
    size_t a = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i < n && rx[i] != '\n') continue;
        const char *line = rx + a;
        size_t ln = i - a;
        a = i + 1;
        const char *at = sm_memmem(line, ln, "$R", 2);
        if (!at) continue;
        ge_sv t = ge_sv_trim(ge_sv_of(at, ln - (size_t)(at - line)));
        if (t.n >= 3 && t.p[2] == ':') {
            if (login_word(t.p + 3, t.n - 3)) return 1;
        } else if (t.n >= 3 && t.p[2] == '?') {
            if (login_word(t.p + 3, t.n - 3)) {
                st_rxlogin_mask(l, t.p, t.n, why);
                return -1;
            }
        }
    }
    return 0;
}
