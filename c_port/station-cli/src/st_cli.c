/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Exécutable de la Station : `main` de crates/station/src/lib.rs (analyse des arguments, ordre
 * des commandes, commandes hors service) ; lot A, tranche 2, point 7.
 *
 * Portées : --version, usage, --config/-c, --check, --enroll-invitation/--enroll-attempts,
 * --add-receiver (et STATION_ADD_RECEIVER=1), l'initialisation sans récepteur,
 * --septentrio-login, --backup-keygen, --list-backup/--restore-backup (--identity, --to),
 * --backup-now, --print-profile (--port, --persist), --import-rtkbase (--device, --enabled,
 * --rtcm-ready, --replace, --force), --apply-profile, --diff-profile, --restore-profile,
 * --simulate-ublox, --upgrade-firmware, --simulate-septentrio, --simulate-unicore
 * (st_cli_rx.c), --reset-password (st_cli_pw.c), --launcher-guard (st_upd_launcher_guard,
 * station-majour/src/st_update.c). */
#define _POSIX_C_SOURCE 200809L
#include "station/st_version.h"
#include "cli_int.h"

#include "c_port/rtkc_noms.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <event2/event.h>
#include <openssl/crypto.h>

#include "station/st_backup.h"
#include "station/st_files.h"
#include "station/st_uiauth.h"
#include "station/st_receivers.h"
#include "station/st_rtkbase.h"
#include "station/st_rxlogin.h"
#include "station/st_valid.h"
#include "station/st_system.h"
#include "station/st_snmp.h"
#include "station/st_storage_lease.h"
#include "station/st_provenance.h"
#include "station/st_update.h"
#include "station/st_url.h"
#include "../../engine/src/ge_json.h"
#include "../../station/src/st_util.h"

#include "st_cli_usage.inc"

#define VERSION ST_VERSION

int st_cli_term_signal;

/* ---- Erreurs ----------------------------------------------------------------------------- */
void st_err_free(st_err *e)
{
    ge_ds_free(&e->msg);
    for (size_t i = 0; i < e->n; i++) ge_ds_free(&e->cause[i]);
    free(e->cause);
    *e = (st_err){0};
}

static void vset(ge_ds *d, const char *fmt, va_list ap)
{
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(nullptr, 0, fmt, ap2);
    va_end(ap2);
    char *s = n >= 0 ? malloc((size_t)n + 1) : nullptr;
    if (s && vsnprintf(s, (size_t)n + 1, fmt, ap) == n)
        ge_ds_catn(d, s, (size_t)n);
    else
        d->oom = true;
    free(s);
}

void st_err_set(st_err *e, const char *fmt, ...)
{
    st_err_free(e);
    va_list ap;
    va_start(ap, fmt);
    vset(&e->msg, fmt, ap);
    va_end(ap);
}

void st_err_context(st_err *e, const char *fmt, ...)
{
    ge_ds *nc = realloc(e->cause, (e->n + 1) * sizeof *nc);
    if (!nc) {
        e->msg.oom = true;
        return;
    }
    e->cause = nc;
    memmove(e->cause + 1, e->cause, e->n * sizeof *nc);
    e->cause[0] = e->msg;
    e->n++;
    e->msg = (ge_ds){0};
    va_list ap;
    va_start(ap, fmt);
    vset(&e->msg, fmt, ap);
    va_end(ap);
}

void st_err_io(st_err *e, int err)
{
    st_err_set(e, "%s (os error %d)", strerror(err), err);
}

void st_err_debug(ge_ds *d, const st_err *e)
{
    ge_ds_catn(d, e->msg.s ? e->msg.s : "", e->msg.len);
    if (!e->n) return;
    ge_ds_cat(d, "\n\nCaused by:");
    for (size_t i = 0; i < e->n; i++) {
        ge_ds_ch(d, '\n');
        /* `Indented` d'anyhow : numéro si plusieurs causes ; lignes suivantes décalées. */
        bool first = true;
        const char *s = e->cause[i].s ? e->cause[i].s : "";
        size_t n = e->cause[i].len;
        size_t a = 0;
        while (a <= n) {
            size_t b = a;
            while (b < n && s[b] != '\n') b++;
            if (first) {
                if (e->n > 1)
                    st_ds_printf(d, "%5zu: ", i);
                else
                    ge_ds_cat(d, "    ");
            } else {
                ge_ds_ch(d, '\n');
                if (b > a) ge_ds_cat(d, e->n > 1 ? "       " : "    ");
            }
            ge_ds_catn(d, s + a, b - a);
            first = false;
            a = b + 1;
        }
    }
}

void st_err_alt(ge_ds *d, const st_err *e)
{
    ge_ds_catn(d, e->msg.s ? e->msg.s : "", e->msg.len);
    for (size_t i = 0; i < e->n; i++) {
        ge_ds_cat(d, ": ");
        ge_ds_catn(d, e->cause[i].s ? e->cause[i].s : "", e->cause[i].len);
    }
}

void st_err_print(const st_err *e)
{
    ge_ds d = {0};
    ge_ds_cat(&d, "Error: ");
    st_err_debug(&d, e);
    ge_ds_ch(&d, '\n');
    fwrite(d.s ? d.s : "", 1, d.len, stderr);
    ge_ds_free(&d);
}

void st_err_from_alt(st_err *e, const char *alt)
{
    st_err_free(e);
    const char *o = strrchr(alt, '(');
    int code = 0;
    if (o && sscanf(o, "(os error %d)", &code) == 1 && code > 0) {
        char io[256];
        snprintf(io, sizeof io, "%s (os error %d)", strerror(code), code);
        size_t li = strlen(io), la = strlen(alt);
        if (la > li + 2 && strcmp(alt + la - li, io) == 0 && alt[la - li - 2] == ':' && alt[la - li - 1] == ' ') {
            st_err_set(e, "%s", io);
            st_err_context(e, "%.*s", (int)(la - li - 2), alt);
            return;
        }
    }
    st_err_set(e, "%s", alt);
}

/* ---- Chemins (std::path) ----------------------------------------------------------------- */
static size_t trim_right(const char *p, size_t n, size_t before)
{
    while (n > before) {
        if (p[n - 1] == '/') {
            n--;
            continue;
        }
        size_t k = n;
        while (k > before && p[k - 1] != '/') k--;
        if (n - k == 1 && p[k] == '.') {
            n = k;
            continue;
        }
        break;
    }
    return n;
}

bool st_rs_parent(const char *p, ge_ds *out)
{
    size_t n = strlen(p);
    bool root = n && p[0] == '/';
    bool cur = !root && n && p[0] == '.' && (n == 1 || p[1] == '/');
    size_t before = (root || cur) ? 1 : 0;
    n = trim_right(p, n, before);
    if (n > before) {
        size_t k = n;
        while (k > before && p[k - 1] != '/') k--;
        size_t m = trim_right(p, k, before);
        ge_ds_catn(out, p, m);
        return true;
    }
    if (cur) {
        ge_ds_cat(out, "");
        return true;
    }
    return false;
}

void st_rs_join(ge_ds *out, const char *base, const char *rel)
{
    if (rel[0] == '/' || !base[0]) {
        ge_ds_cat(out, rel);
        return;
    }
    ge_ds_cat(out, base);
    if (base[strlen(base) - 1] != '/') ge_ds_ch(out, '/');
    ge_ds_cat(out, rel);
}

/* `config.parent()` ou « . » (et « . » si vide, pour --backup-now). */
static void parent_or_dot(ge_ds *d, const char *config, bool empty_is_dot)
{
    if (!st_rs_parent(config, d)) ge_ds_cat(d, ".");
    if (empty_is_dot && !d->len) ge_ds_cat(d, ".");
    if (!d->s) ge_ds_cat(d, "");
}

/* ---- Lecture de fichiers comme std::fs ---------------------------------------------------- */
/* `std::fs::read_to_string` : 0, ou -errno (-EILSEQ : UTF-8 invalide). */
static int read_text(const char *path, ge_ds *out)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    char buf[65536];
    for (;;) {
        ssize_t r = read(fd, buf, sizeof buf);
        if (r < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            close(fd);
            return -e;
        }
        if (r == 0) break;
        ge_ds_catn(out, buf, (size_t)r);
    }
    close(fd);
    if (!out->s) ge_ds_cat(out, "");
    if (!ge_utf8_valid(out->s, out->len)) return -EILSEQ;
    return 0;
}

/* `config_file::read_external(path)` : 0, ou -1 et le texte `Display` de l'erreur. */
static int read_external(const char *path, ge_ds *out, ge_ds *err)
{
    if (!path[0]) {
        ge_ds_cat(err, "cannot make an empty path absolute");
        return -1;
    }
    ge_ds abs = {0};
    if (path[0] != '/') {
        char cwd[4096];
        if (!getcwd(cwd, sizeof cwd)) {
            st_ds_printf(err, "%s (os error %d)", strerror(errno), errno);
            return -1;
        }
        ge_ds_cat(&abs, cwd);
        ge_ds_ch(&abs, '/');
    }
    ge_ds_cat(&abs, path);
    int r = st_cf_read_secret_err(abs.s, ST_CONFIG_MAX_BYTES, out, err);
    ge_ds_free(&abs);
    return r ? -1 : 0;
}

static void err_read(st_err *e, int r)
{
    if (r == -EILSEQ)
        st_err_set(e, "stream did not contain valid UTF-8");
    else
        st_err_io(e, -r);
}

/* `Config::load(path)`. */
static int config_load(const char *path, st_config *c, st_err *e)
{
    ge_ds t = {0};
    int r = read_text(path, &t);
    if (r) {
        ge_ds_free(&t);
        err_read(e, r);
        st_err_context(e, "lecture de %s", path);
        return -1;
    }
    bool ok = st_config_parse(t.s, t.len, c);
    ge_ds_free(&t);
    if (!ok) {
        /* Écart voulu : le texte de l'erreur TOML (ligne, colonne, extrait) n'est pas reproduit. */
        st_err_set(e, "station.toml invalide");
        return -1;
    }
    return 0;
}

int config_load_cli(const char *path, st_config *c, st_err *e) { return config_load(path, c, e); }

/* Texte `{:#}` en chaîne : coupé à chaque « : » collé au mot qui précède (les « : » des
 * messages français ont une espace avant). */
static void err_from_chain(st_err *e, const char *alt)
{
    st_err_free(e);
    size_t n = strlen(alt), a = 0;
    size_t cut[64], nc = 0;
    for (size_t i = 1; i + 1 < n && nc < 64; i++)
        if (alt[i] == ':' && alt[i + 1] == ' ' && alt[i - 1] != ' ') cut[nc++] = i;
    /* du bas vers le haut */
    size_t end = n;
    for (size_t k = nc + 1; k-- > 0;) {
        a = k ? cut[k - 1] + 2 : 0;
        if (k == nc)
            st_err_set(e, "%.*s", (int)(end - a), alt + a);
        else
            st_err_context(e, "%.*s", (int)(end - a), alt + a);
        end = k ? cut[k - 1] : 0;
    }
}

int cli_validate(const st_config *c, st_mode mode, st_err *e)
{
    ge_ds m = {0};
    if (st_config_validate(c, mode, &m) == ST_VALID_OK) {
        if (st_serial_conflict(nullptr,c,&m) && m.s) fprintf(stderr,"WARN %s\n",m.s);
        ge_ds_free(&m);
        return 0;
    }
    const char *t = m.s ? m.s : "";
    ge_ds full = {0};
    if (!strcmp(t, "adresse du hub invalide")) {
        /* cause : erreur de `Url::parse` de la première adresse refusée */
        for (size_t k = 0; k < c->n_hub && !full.len; k++) {
            st_url u;
            const char *url = c->hub[k].url ? c->hub[k].url : "";
            st_url_err r = st_url_parse(url, strlen(url), &u);
            if (r == ST_URL_OK)
                st_url_free(&u);
            else
                st_ds_printf(&full, "%s: %s", t, st_url_err_text(r));
        }
    } else if (!strncmp(t, "[snmp]", 6) && c->has_snmp) {
        (void)st_snmp_config_validate(&c->snmp, &full);
    } else if (strstr(t, " : push (envoi RINEX)")) {
        for (size_t k = 0; k < c->n_pipelines && !full.len; k++)
            for (size_t j = 0; j < c->pipelines[k].n_outputs && !full.len; j++) {
                const st_output *o = &c->pipelines[k].outputs[j];
                ge_ds w = {0};
                if (o->kind == ST_OUT_RINEX && o->push && !st_backup_check_remote(o->push, &w))
                    st_ds_printf(&full, "%s: %s", t, w.s ? w.s : "");
                ge_ds_free(&w);
            }
    }
    if (full.len)
        err_from_chain(e, full.s);
    else
        st_err_set(e, "%s", t);
    ge_ds_free(&full);
    ge_ds_free(&m);
    return -1;
}

static int validate(const st_config *c, bool master, st_err *e)
{
    return cli_validate(c, st_edition_mode(master), e);
}

static const char *edition_name(bool master) { return st_prov_nom(master); }

/* ---- Analyse des arguments ---------------------------------------------------------------- */
void st_cli_usage(ge_ds *d, const char *bin)
{
    for (size_t k = 0; k < sizeof USAGE_LINES / sizeof *USAGE_LINES; k++) {
        if (k) ge_ds_ch(d, '\n');
        const char *s = USAGE_LINES[k];
        for (;;) {
            const char *b = strstr(s, "{bin}");
            if (!b) break;
            ge_ds_catn(d, s, (size_t)(b - s));
            ge_ds_cat(d, bin);
            s = b + 5;
        }
        ge_ds_cat(d, s);
    }
}

void st_cli_args_free(st_cli_args *a)
{
    free(a->devices);
    a->devices = nullptr;
}

/* `str::parse::<uN>()` : 0 et la valeur ; 1 vide, 2 chiffre invalide, 3 trop grand. */
static int parse_uint(const char *s, uint64_t max, uint64_t *out)
{
    if (*s == '+') s++;
    else if (!*s) return 1;
    if (!*s) return 2;
    uint64_t v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return 2;
        if (v > (max - (uint64_t)(*s - '0')) / 10) {
            /* chiffres suivants encore lus par Rust : un chiffre invalide plus loin l'emporte ? Non :
             * Rust s'arrête au dépassement. */
            return 3;
        }
        v = v * 10 + (uint64_t)(*s - '0');
    }
    *out = v;
    return 0;
}

static const char *const INT_ERR[] = {"", "cannot parse integer from empty string", "invalid digit found in string",
                                      "number too large to fit in target type"};

static bool utf8_arg(const char *s) { return ge_utf8_valid(s, strlen(s)); }

st_cli_action st_cli_parse(int argc, char *const *argv, const char *config_env, bool add_env, st_cli_args *a,
                           st_err *err)
{
    *a = (st_cli_args){0};
    /* Renommage rtkc (docs/renommage-rtkc.md) : /etc/rtkc-station/station.toml s'il existe, sinon
     * l'ancien chemin (que pose encore install.sh), avec un avertissement s'il existe. */
    static bool averti;
    a->config = config_env ? config_env
                           : rtkc_chemin_repli("/etc/rtkc-station/station.toml", "/etc/rtkc-station/station.toml",
                                               &averti);
    a->add = add_env;
    a->baud = 115200;
    bool simulate_septentrio_unicore = false;
    const char *backup_read_name = nullptr;
    int i = 1;
#define NEXT(msg)                                                                                                     \
    do {                                                                                                              \
        if (i + 1 >= argc) {                                                                                          \
            st_err_set(err, "%s", msg);                                                                               \
            return a->action = ST_CLI_ERROR;                                                                          \
        }                                                                                                             \
        if (!utf8_arg(argv[i + 1])) goto non_utf8;                                                                    \
        v = argv[++i];                                                                                                \
    } while (0)
    for (; i < argc; i++) {
        const char *s = argv[i];
        const char *v = nullptr;
        if (!utf8_arg(s)) goto non_utf8;
        if (!strcmp(s, "--config") || !strcmp(s, "-c")) {
            NEXT("--config attend un chemin");
            a->config = v;
        } else if (!strcmp(s, "--check")) {
            a->check = true;
        } else if (!strcmp(s, "--enroll-attempts")) {
            NEXT("nombre de tentatives attendu");
            uint64_t n = 0;
            int r = parse_uint(v, 255, &n);
            if (r) {
                st_err_set(err, "%s", INT_ERR[r]);
                return a->action = ST_CLI_ERROR;
            }
            if (n < 1 || n > 6) {
                st_err_set(err, "1 à 6 tentatives requises");
                return a->action = ST_CLI_ERROR;
            }
            a->enrollment_attempts = (unsigned)n;
        } else if (!strcmp(s, "--enroll-invitation")) {
            NEXT("fichier invitation attendu");
            a->enrollment = v;
        } else if (!strcmp(s, "--add-receiver")) {
            a->add = true;
        } else if (!strcmp(s, "--print-profile")) {
            NEXT("--print-profile attend un récepteur");
            a->profile = v;
        } else if (!strcmp(s, "--port")) {
            NEXT("--port attend uart1, uart2, usb ou usb2");
            a->port = v;
        } else if (!strcmp(s, "--persist")) {
            a->persist = true;
        } else if (!strcmp(s, "--apply-profile")) {
            NEXT("--apply-profile attend un récepteur");
            a->apply_model = v;
        } else if (!strcmp(s, "--diff-profile")) {
            NEXT("--diff-profile attend un récepteur");
            a->diff_model = v;
        } else if (!strcmp(s, "--restore-profile")) {
            NEXT("--restore-profile attend le chemin d'une sauvegarde");
            a->restore = v;
        } else if (!strcmp(s, "--simulate-ublox")) {
            NEXT("--simulate-ublox attend <adresse:port>");
            a->simulate = (const char *const *)&argv[i - 1];
            a->n_simulate = 2;
            simulate_septentrio_unicore = false;
        } else if (!strcmp(s, "--baud")) {
            uint64_t b = 0;
            if (i + 1 >= argc || (utf8_arg(argv[i + 1]) && parse_uint(argv[i + 1], UINT32_MAX, &b))) {
                if (i + 1 < argc) i++;
                st_err_set(err, "--baud attend un débit");
                return a->action = ST_CLI_ERROR;
            }
            if (!utf8_arg(argv[i + 1])) goto non_utf8;
            i++;
            a->baud = (uint32_t)b;
        } else if (!strcmp(s, "--yes") || !strcmp(s, "-y")) {
            a->yes = true;
        } else if (!strcmp(s, "--import-rtkbase")) {
            NEXT("--import-rtkbase attend le chemin de settings.conf");
            a->import = v;
        } else if (!strcmp(s, "--upgrade-firmware")) {
            NEXT("--upgrade-firmware attend le chemin du fichier .suf");
            a->upgrade = v;
        } else if (!strcmp(s, "--tcp")) {
            NEXT("--tcp attend hôte:port");
            a->tcp = v;
        } else if (!strcmp(s, "--expect-version")) {
            NEXT("--expect-version attend une version");
            a->expect_version = v;
        } else if (!strcmp(s, "--simulate-septentrio") || !strcmp(s, "--simulate-unicore")) {
            for (int k = i + 1; k < argc; k++)
                if (!utf8_arg(argv[k])) goto non_utf8;
            if (argc - i < 3) {
                st_err_set(err, "%s attend <adresse:port> <fichier> [avant après]", s);
                return a->action = ST_CLI_ERROR;
            }
            a->simulate = (const char *const *)&argv[i];
            a->n_simulate = (size_t)(argc - i);
            simulate_septentrio_unicore = true;
            i = argc;
        } else if (!strcmp(s, "--device")) {
            NEXT("--device attend un chemin");
            const char **nd = realloc(a->devices, (a->n_devices + 1) * sizeof *nd);
            if (!nd) {
                st_err_set(err, "mémoire épuisée");
                return a->action = ST_CLI_ERROR;
            }
            a->devices = nd;
            a->devices[a->n_devices++] = v;
        } else if (!strcmp(s, "--rtcm-ready")) {
            NEXT("--rtcm-ready attend une liste");
            a->rtcm_ready = v;
        } else if (!strcmp(s, "--enabled")) {
            NEXT("--enabled attend une liste");
            a->enabled = v;
        } else if (!strcmp(s, "--backup-now")) {
            a->backup_now = true;
        } else if (!strcmp(s, "--septentrio-login")) {
            NEXT("--septentrio-login attend un fichier (ou -)");
            a->septentrio_login = v;
        } else if (!strcmp(s, "--backup-keygen")) {
            NEXT("--backup-keygen attend un fichier");
            a->backup_keygen = v;
        } else if (!strcmp(s, "--list-backup") || !strcmp(s, "--restore-backup")) {
            backup_read_name = s;
            if (i + 1 >= argc) {
                st_err_set(err, "%s attend une archive", s);
                return a->action = ST_CLI_ERROR;
            }
            if (!utf8_arg(argv[i + 1])) goto non_utf8;
            a->backup_write = !strcmp(s, "--restore-backup");
            a->backup_archive = argv[++i];
        } else if (!strcmp(s, "--identity")) {
            NEXT("--identity attend la clé privée");
            a->identity = v;
        } else if (!strcmp(s, "--to")) {
            NEXT("--to attend un dossier");
            a->restore_to = v;
        } else if (!strcmp(s, "--reset-password")) {
            a->reset_password = true;
        } else if (!strcmp(s, "--replace")) {
            a->replace = true;
        } else if (!strcmp(s, "--force")) {
            a->force = true;
        } else if (!strcmp(s, "--version") || !strcmp(s, "-V")) {
            return a->action = ST_CLI_VERSION;
        } else {
            return a->action = ST_CLI_USAGE;
        }
    }
#undef NEXT
    (void)simulate_septentrio_unicore;
    (void)backup_read_name;
    if (a->enrollment_attempts && !a->enrollment) {
        st_err_set(err, "--enroll-attempts requiert --enroll-invitation");
        return a->action = ST_CLI_ERROR;
    }
    if (a->enrollment) {
        for (int k = 1; k < argc; k += 2) {
            const char *s = argv[k];
            if (strcmp(s, "--config") && strcmp(s, "-c") && strcmp(s, "--enroll-invitation") &&
                strcmp(s, "--enroll-attempts")) {
                st_err_set(err, "l'appairage initial ne peut pas être combiné à une autre action");
                return a->action = ST_CLI_ERROR;
            }
        }
    }
    /* Ordre des commandes de `main`. */
    if (a->simulate) return a->action = ST_CLI_SIMULATE;
    if (a->reset_password) return a->action = ST_CLI_RESET_PASSWORD;
    if (a->septentrio_login) return a->action = ST_CLI_SEPTENTRIO_LOGIN;
    if (a->backup_keygen) return a->action = ST_CLI_BACKUP_KEYGEN;
    if (a->backup_archive) return a->action = ST_CLI_BACKUP_READ;
    if (a->backup_now) return a->action = ST_CLI_BACKUP_NOW;
    if (a->upgrade) return a->action = ST_CLI_UPGRADE;
    if (a->import) return a->action = ST_CLI_IMPORT;
    if (a->profile) return a->action = ST_CLI_PRINT_PROFILE;
    if (a->restore) return a->action = ST_CLI_RESTORE_PROFILE;
    if (a->apply_model || a->diff_model) return a->action = ST_CLI_APPLY_PROFILE;
    if (a->enrollment) return a->action = ST_CLI_ENROLL;
    if (a->check) return a->action = ST_CLI_CHECK;
    if (a->add) return a->action = ST_CLI_ADD;
    return a->action = ST_CLI_RUN;
non_utf8:
    /* Rust : `std::env::args()` panique sur un argument non UTF-8 (code 101). Écart voulu : le
     * texte de la panique (emplacement dans la bibliothèque standard) n'est pas reproduit. */
    st_err_set(err, "argument non UTF-8");
    return a->action = ST_CLI_ERROR;
}

/* ---- Commandes ---------------------------------------------------------------------------- */
static int cmd_check(const char *config, bool master, st_err *e)
{
    st_config c;
    if (config_load(config, &c, e)) return -1;
    if (validate(&c, master, e)) {
        st_config_free(&c);
        return -1;
    }
    printf("%s : configuration valide pour %s\n", config, edition_name(master));
    for (size_t i = 0; i < c.n_pipelines; i++) {
        const st_pipeline *p = &c.pipelines[i];
        printf("  chaîne %s\n", p->id);
        for (size_t j = 0; j < p->n_inputs; j++) {
            ge_ds l = {0};
            st_input_label(&l, &p->inputs[j]);
            printf("    entrée  %s\n", l.s ? l.s : "");
            ge_ds_free(&l);
        }
        for (size_t j = 0; j < p->n_outputs; j++) {
            ge_ds l = {0};
            st_output_label(&l, &p->outputs[j]);
            printf("    sortie  %s\n", l.s ? l.s : "");
            ge_ds_free(&l);
        }
    }
    st_config_free(&c);
    return 0;
}

static int cmd_septentrio_login(const char *config, const char *src, st_err *e)
{
    ge_ds t = {0};
    int r;
    if (!strcmp(src, "-")) {
        char buf[65536];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, stdin)) > 0) ge_ds_catn(&t, buf, n);
        if (!t.s) ge_ds_cat(&t, "");
        r = ferror(stdin) ? -EIO : ge_utf8_valid(t.s, t.len) ? 0 : -EILSEQ;
        if (r) {
            /* `read_to_string` de l'entrée standard : erreur propagée telle quelle. */
            st_secret_free(&t);
            err_read(e, r);
            return -1;
        }
    } else {
        r = read_text(src, &t);
        if (r) {
            st_secret_free(&t);
            st_err rd = {0};
            err_read(&rd, r);
            st_err_set(e, "lecture de %s : %s", src, rd.msg.s ? rd.msg.s : "");
            st_err_free(&rd);
            return -1;
        }
    }
    st_rxlogin l;
    ge_ds m = {0};
    bool ok = st_rxlogin_parse(&l, t.s, t.len, &m);
    st_secret_free(&t);
    if (!ok) {
        st_err_from_alt(e, m.s ? m.s : "");
        ge_ds_free(&m);
        return -1;
    }
    ge_ds dir = {0}, p = {0};
    parent_or_dot(&dir, config, false);
    ok = st_rxlogin_save(&l, dir.s, &p, &m);
    st_rxlogin_free(&l);
    ge_ds_free(&dir);
    if (!ok) {
        st_err_from_alt(e, m.s ? m.s : "");
        ge_ds_free(&m);
        ge_ds_free(&p);
        return -1;
    }
    printf("utilisateur du récepteur enregistré dans %s (0600) ; envoyé avant les commandes Septentrio (profil, "
           "firmware)\n",
           p.s ? p.s : "");
    ge_ds_free(&p);
    ge_ds_free(&m);
    return 0;
}

static int cmd_backup_keygen(const char *path, st_err *e)
{
    ge_ds pub = {0}, m = {0};
    if (!st_backup_keygen(path, &pub, &m)) {
        st_err_from_alt(e, m.s ? m.s : "");
        ge_ds_free(&m);
        ge_ds_free(&pub);
        return -1;
    }
    printf("clé privée : %s (0600) — à garder hors de la station (gestionnaire de mots de passe, clé USB rangée) ; "
           "sans elle, aucune sauvegarde ne se relit\n",
           path);
    printf("clé publique, pour [backup] recipients de station.toml :\n  %s\n", pub.s ? pub.s : "");
    ge_ds_free(&pub);
    ge_ds_free(&m);
    return 0;
}

static int cmd_backup_read(const st_cli_args *a, st_err *e)
{
    if (!a->identity) {
        st_err_set(e, "--identity <clé privée age> requis");
        return -1;
    }
    ge_ds m = {0};
    if (!a->backup_write) {
        sj *l = nullptr;
        if (!st_backup_list(a->backup_archive, a->identity, &l, &m)) {
            st_err_from_alt(e, m.s ? m.s : "");
            ge_ds_free(&m);
            return -1;
        }
        for (size_t i = 0; i < sj_len(l); i++) {
            const sj *it = sj_at(l, i);
            const char *p = "";
            size_t pn = 0;
            uint64_t n = 0;
            (void)sj_as_str(sj_at(it, 0), &p, &pn);
            (void)sj_as_u64(sj_at(it, 1), &n);
            printf("%10llu  %.*s\n", (unsigned long long)n, (int)pn, p);
        }
        sj_free(l);
        ge_ds_free(&m);
        return 0;
    }
    ge_ds to = {0};
    if (a->restore_to) {
        ge_ds_cat(&to, a->restore_to);
    } else {
        ge_ds par = {0};
        if (!st_rs_parent(a->backup_archive, &par)) ge_ds_cat(&par, ".");
        char name[64];
        time_t now = time(nullptr);
        struct tm tm;
        gmtime_r(&now, &tm);
        strftime(name, sizeof name, "restauration-%Y%m%dT%H%M%SZ", &tm);
        st_rs_join(&to, par.s ? par.s : "", name);
        ge_ds_free(&par);
    }
    size_t n = 0;
    if (!st_backup_restore(a->backup_archive, a->identity, to.s, &n, &m)) {
        st_err_from_alt(e, m.s ? m.s : "");
        ge_ds_free(&m);
        ge_ds_free(&to);
        return -1;
    }
    printf("%zu fichiers restaurés et vérifiés dans %s (0700) : comparer puis recopier à la main (station arrêtée)\n", n,
           to.s);
    ge_ds_free(&to);
    ge_ds_free(&m);
    return 0;
}

/* `serde_json::to_string_pretty(&backup::Status)`. */
static void status_pretty(ge_ds *d, const st_bk_status *s)
{
    ge_ds_cat(d, "{\n  \"at_utc\": ");
    ge_json_str(d, s->at_utc ? s->at_utc : "", s->at_utc ? strlen(s->at_utc) : 0);
    st_ds_printf(d, ",\n  \"ok\": %s,\n  \"file\": ", s->ok ? "true" : "false");
    if (s->file)
        ge_json_str(d, s->file, strlen(s->file));
    else
        ge_ds_cat(d, "null");
    st_ds_printf(d, ",\n  \"size\": %llu,\n  \"files\": %llu,\n  \"skipped\": %llu,\n  \"local\": %s,\n  \"remote\": %s",
                 (unsigned long long)s->size, (unsigned long long)s->files, (unsigned long long)s->skipped,
                 s->local ? "true" : "false", s->remote ? "true" : "false");
    ge_ds_cat(d, ",\n  \"error\": ");
    if (s->error)
        ge_json_str(d, s->error, strlen(s->error));
    else
        ge_ds_cat(d, "null");
    ge_ds_cat(d, ",\n  \"next_utc\": ");
    if (s->next_utc)
        ge_json_str(d, s->next_utc, strlen(s->next_utc));
    else
        ge_ds_cat(d, "null");
    ge_ds_cat(d, "\n}");
}

typedef struct {
    struct event_base *base;
    ge_ds out;
    bool ok, done;
} bk_wait;

static void bk_done(void *arg, const st_bk_status *st)
{
    bk_wait *w = arg;
    status_pretty(&w->out, st);
    w->ok = st->ok;
    w->done = true;
    event_base_loopbreak(w->base);
}

static int cmd_backup_now(const char *config, bool master, st_err *e)
{
    st_config c;
    if (config_load(config, &c, e)) return -1;
    if (validate(&c, master, e)) {
        st_config_free(&c);
        return -1;
    }
    if (!c.has_backup) {
        st_err_set(e, "pas de section [backup] dans %s", config);
        st_config_free(&c);
        return -1;
    }
    ge_ds base = {0}, state = {0};
    parent_or_dot(&base, config, true);
    const char *env = getenv("STATION_BASE_DIR");
    ge_ds_cat(&state, env ? env : base.s);
    const char *dirs[64];
    size_t nd = st_config_file_output_dirs(&c, dirs, 64);
    if (nd > 64) nd = 64;
    ge_ds ex[64] = {0};
    const char *exp[64];
    for (size_t k = 0; k < nd; k++) {
        st_rs_join(&ex[k], base.s, dirs[k]);
        exp[k] = ex[k].s;
    }
    struct event_base *eb = event_base_new();
    bk_wait w = {.base = eb};
    st_bk_run *r = eb ? st_backup_run_once(eb, &c.backup, c.name ? c.name : "", base.s, state.s, exp, nd, bk_done, &w)
                      : nullptr;
    const char **nf = nullptr;
    size_t n_nf = 0;
    if (r && (!st_backup_config_files(&c, config, &nf, &n_nf) || !st_backup_run_files(r, nf, n_nf))) {
        st_backup_run_cancel(r);
        r = nullptr;
    }
    free(nf);
    if (r && !w.done) event_base_dispatch(eb);
    int rc = 0;
    if (!w.done) {
        st_err_set(e, "mémoire épuisée");
        rc = -1;
    } else {
        printf("%.*s\n", (int)w.out.len, w.out.s ? w.out.s : "");
        rc = w.ok ? 0 : 1;
    }
    ge_ds_free(&w.out);
    if (eb) event_base_free(eb);
    for (size_t k = 0; k < nd; k++) ge_ds_free(&ex[k]);
    ge_ds_free(&base);
    ge_ds_free(&state);
    st_config_free(&c);
    return rc == 1 ? 1 : rc;
}

static const char *model_debug(st_rx_model m)
{
    switch (m) {
    case ST_RX_UBLOX_X20P: return "UbloxX20p";
    case ST_RX_UBLOX_RAW: return "UbloxRaw";
    case ST_RX_UNICORE_UM980: return "UnicoreUm980";
    case ST_RX_SEPTENTRIO_MOSAIC: return "SeptentrioMosaic";
    }
    return "";
}
static const char *port_debug(st_rx_port p)
{
    switch (p) {
    case ST_RXP_UART1: return "Uart1";
    case ST_RXP_UART2: return "Uart2";
    case ST_RXP_USB: return "Usb";
    case ST_RXP_USB2: return "Usb2";
    }
    return "";
}

static int cmd_print_profile(const st_cli_args *a, st_err *e)
{
    st_rx_model model;
    st_rx_port port = ST_RXP_UART2;
    ge_ds m = {0};
    if (st_rx_model_parse(a->profile, &model, &m) || (a->port && st_rx_port_parse(a->port, &port, &m))) {
        st_err_from_alt(e, m.s ? m.s : "");
        ge_ds_free(&m);
        return -1;
    }
    uint32_t systems[] = {'G', 'R', 'E', 'C'};
    st_base_setup s = {.port = port,
                       .rate_hz = 1,
                       .msm = 7,
                       .systems = systems,
                       .n_systems = 4,
                       .survey_s = 300,
                       .position_every_s = 10,
                       .ephemeris_every_s = 10,
                       .persist = a->persist};
    struct stat sb;
    if (stat(a->config, &sb) == 0) {
        st_config c;
        if (config_load(a->config, &c, e)) return -1;
        if (c.n_pipelines && c.pipelines[0].has_station)
            s.has_ecef = st_station_position_ecef(&c.pipelines[0].station, s.ecef);
        st_config_free(&c);
    }
    fprintf(stderr, "# profil %s (%s, port %s, %s) — affiché seulement, rien n'est envoyé au récepteur\n",
            model_debug(model), s.has_ecef ? "position déclarée" : "levé automatique de 300 s", port_debug(port),
            a->persist ? "configuration gravée" : "rien n'est gravé : couper l'alimentation défait l'essai");
    ge_ds out = {0};
    if (st_rx_render(model, &s, &out, &m)) {
        st_err_from_alt(e, m.s ? m.s : "");
        ge_ds_free(&m);
        ge_ds_free(&out);
        return -1;
    }
    printf("%.*s\n", (int)out.len, out.s ? out.s : "");
    ge_ds_free(&out);
    ge_ds_free(&m);
    return 0;
}

/* `rtkbase_septentrio_cfg(settings)`. */
typedef struct {
    char *path;
    bool has415;
} cfgf;
static int cmp_cfgf(const void *x, const void *y)
{
    const cfgf *a = x, *b = y;
    return (int)b->has415 - (int)a->has415;
}
static char *septentrio_cfg(const char *settings)
{
    ge_ds par = {0}, dir = {0};
    if (!st_rs_parent(settings, &par)) return nullptr;
    st_rs_join(&dir, par.s ? par.s : "", "receiver_cfg");
    ge_ds_free(&par);
    DIR *d = opendir(dir.s && dir.len ? dir.s : ".");
    if (!d) {
        ge_ds_free(&dir);
        return nullptr;
    }
    cfgf *f = calloc(129, sizeof *f);
    size_t n = 0, all = 0;
    struct dirent *de;
    while (f && (de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (++all > 128) break;
        char low[256];
        size_t ln = strlen(de->d_name);
        bool utf8 = ge_utf8_valid(de->d_name, ln);
        for (size_t k = 0; k < ln && k < sizeof low - 1; k++)
            low[k] = (char)((de->d_name[k] >= 'A' && de->d_name[k] <= 'Z') ? de->d_name[k] + 32 : de->d_name[k]);
        low[ln < sizeof low - 1 ? ln : sizeof low - 1] = 0;
        if (!utf8 || strncmp(low, "septentrio", 10) || ln < 4 || strcmp(low + ln - 4, ".cfg")) continue;
        ge_ds p = {0};
        st_rs_join(&p, dir.s, de->d_name);
        f[n].path = st_ds_take(&p);
        /* `to_string_lossy().contains("4.15")` : sur le chemin entier. */
        f[n].has415 = f[n].path && strstr(f[n].path, "4.15");
        if (f[n].path) n++;
    }
    closedir(d);
    ge_ds_free(&dir);
    char *found = nullptr;
    if (f && all <= 128) {
        /* tri stable (sort_by_key) : insertion */
        for (size_t i = 1; i < n; i++)
            for (size_t j = i; j > 0 && cmp_cfgf(&f[j - 1], &f[j]) > 0; j--) {
                cfgf t = f[j];
                f[j] = f[j - 1];
                f[j - 1] = t;
            }
        for (size_t i = 0; i < n && !found; i++) {
            ge_ds t = {0};
            ge_ds why = {0};
            int rr = read_external(f[i].path, &t, &why);
            ge_ds_free(&why);
            if (rr == 0) {
                st_rxlogin l;
                if (st_rxlogin_from_command_file(&l, t.s ? t.s : "", t.len) == 1) {
                    st_rxlogin_free(&l);
                    found = st_ds_take(&t);
                }
            }
            st_secret_free(&t);
        }
    }
    for (size_t i = 0; i < n; i++) free(f[i].path);
    free(f);
    return found;
}

static int write_secret_file(const char *path, const char *v, int *err)
{
    /* Écart voulu (sécurité) : le Rust suit un lien symbolique posé à ce nom (le secret part ailleurs, et
     * set_permissions change la cible) ; le C refuse (O_NOFOLLOW). */
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        *err = errno;
        return -1;
    }
    size_t n = strlen(v), off = 0;
    while (off < n) {
        ssize_t w = write(fd, v + off, n - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            *err = errno;
            close(fd);
            return -1;
        }
        off += (size_t)w;
    }
    close(fd);
    if (chmod(path, 0600)) {
        *err = errno;
        return -1;
    }
    return 0;
}

static int copy_file(const char *from, const char *to, int *err)
{
    int in = open(from, O_RDONLY | O_CLOEXEC);
    if (in < 0) {
        *err = errno;
        return -1;
    }
    struct stat sb;
    if (fstat(in, &sb)) {
        *err = errno;
        close(in);
        return -1;
    }
    int out = open(to, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, sb.st_mode & 07777);
    if (out < 0) {
        *err = errno;
        close(in);
        return -1;
    }
    char buf[65536];
    ssize_t r;
    while ((r = read(in, buf, sizeof buf)) > 0) {
        ssize_t off = 0;
        while (off < r) {
            ssize_t w = write(out, buf + off, (size_t)(r - off));
            if (w < 0) {
                *err = errno;
                close(in);
                close(out);
                return -1;
            }
            off += w;
        }
    }
    int e = r < 0 ? errno : 0;
    (void)fchmod(out, sb.st_mode & 07777);
    close(in);
    close(out);
    if (e) {
        *err = e;
        return -1;
    }
    return 0;
}

/* `create_dir_all` puis 0700. */
static int mkdir_all(const char *path, int *err)
{
    struct stat sb;
    if (stat(path, &sb) == 0 && S_ISDIR(sb.st_mode)) return 0;
    char *p = st_strdup(path);
    if (!p) {
        *err = ENOMEM;
        return -1;
    }
    for (char *q = p + 1; *q; q++) {
        if (*q != '/') continue;
        *q = 0;
        if (mkdir(p, 0777) && errno != EEXIST) {
            *err = errno;
            free(p);
            return -1;
        }
        *q = '/';
    }
    int r = mkdir(p, 0777);
    if (r && errno == EEXIST && stat(p, &sb) == 0 && S_ISDIR(sb.st_mode)) r = 0;
    else if (r) *err = errno;
    free(p);
    return r;
}

static int cmd_import(const st_cli_args *a, bool master, st_err *e)
{
    ge_ds text = {0}, m = {0};
    if (read_external(a->import, &text, &m)) {
        st_err_set(e, "lecture de %s : %s", a->import, m.s ? m.s : "");
        ge_ds_free(&m);
        st_secret_free(&text);
        return -1;
    }
    st_rtk_options o = {.master = master};
    if (a->enabled) {
        if (!st_rtk_enabled_parse(&o.enabled, a->enabled, strlen(a->enabled), &m)) {
            st_err_from_alt(e, m.s ? m.s : "");
            ge_ds_free(&m);
            ge_ds_free(&text);
            return -1;
        }
        o.has_enabled = true;
    }
    char *rcfg = septentrio_cfg(a->import);
    o.receiver_cfg = rcfg;
    o.receiver_cfg_n = rcfg ? strlen(rcfg) : 0;
    st_rtk_device *dev = calloc(a->n_devices + 1, sizeof *dev);
    char **owned = calloc(2 * a->n_devices + 1, sizeof *owned);
    const char **ready = nullptr;
    size_t nready = 0;
    int rc = -1;
    st_rtk_settings set = {0};
    st_rtk_import imp = {0};
    if (!dev || !owned) {
        st_err_set(e, "mémoire épuisée");
        goto out;
    }
    size_t nd = 0;
    for (size_t k = 0; k < a->n_devices; k++) {
        const char *d = a->devices[k];
        const char *eq = strchr(d, '=');
        char *id, *path;
        if (eq && d[0] != '/') {
            ge_sv i = ge_sv_trim(ge_sv_of(d, (size_t)(eq - d)));
            ge_sv p = ge_sv_trim(ge_sv_cstr(eq + 1));
            id = st_strndup(i.p, i.n);
            path = st_strndup(p.p, p.n);
        } else {
            id = st_strdup("main");
            path = st_strdup(d);
        }
        owned[2 * k] = id;
        owned[2 * k + 1] = path;
        if (!id || !path) {
            st_err_set(e, "mémoire épuisée");
            goto out;
        }
        for (size_t j = 0; j < nd; j++)
            if (!strcmp(dev[j].id, id)) {
                st_err_set(e, "--device donné deux fois pour %s", id);
                goto out;
            }
        dev[nd].id = id;
        dev[nd].path = path;
        nd++;
    }
    o.devices = dev;
    o.n_devices = nd;
    if (a->rtcm_ready) {
        const char *s = a->rtcm_ready;
        ready = calloc(strlen(s) + 1, sizeof *ready);
        char *copy = st_strdup(s);
        if (!ready || !copy) {
            free(copy);
            st_err_set(e, "mémoire épuisée");
            goto out;
        }
        owned[2 * a->n_devices] = copy;
        for (char *tok = copy;;) {
            char *c = strchr(tok, ',');
            if (c) *c = 0;
            ge_sv t = ge_sv_trim(ge_sv_cstr(tok));
            if (t.n) {
                ((char *)t.p)[t.n] = 0;
                ready[nready++] = t.p;
            }
            if (!c) break;
            tok = c + 1;
        }
        o.rtcm_ready = ready;
        o.n_rtcm_ready = nready;
    }
    if (!st_rtk_parse_settings(&set, text.s ? text.s : "", text.len) ||
        !st_rtk_import_run(&set, &o, &imp, &m)) {
        st_err_from_alt(e, m.len ? m.s : "mémoire épuisée");
        goto out;
    }
    for (size_t k = 0; k < imp.n_warnings; k++) fprintf(stderr, "attention : %s\n", imp.warnings[k]);
    for (size_t k = 0; k < imp.n_blocking; k++) fprintf(stderr, "BLOQUANT : %s\n", imp.blocking[k]);
    if (imp.n_blocking && !a->force) {
        fprintf(stderr, "rien n'a été écrit (--force pour écrire quand même)\n");
        rc = 3;
        goto out;
    }
    {
        st_config c;
        if (!st_config_parse(imp.toml.s ? imp.toml.s : "", imp.toml.len, &c)) {
            st_err_set(e, "station.toml invalide");
            goto out;
        }
        int v = validate(&c, master, e);
        st_config_free(&c);
        if (v) goto out;
    }
    struct stat sb;
    int ioe = 0;
    if (stat(a->config, &sb) == 0) {
        if (!a->replace) {
            st_err_set(e, "%s existe déjà : --replace pour le remplacer (une copie .bak est gardée)", a->config);
            goto out;
        }
        /* `with_extension("toml.<pid>.bak")` */
        ge_ds bak = {0};
        const char *slash = strrchr(a->config, '/');
        const char *base = slash ? slash + 1 : a->config;
        const char *dot = strrchr(base, '.');
        size_t keep = (dot && dot != base) ? (size_t)(dot - a->config) : strlen(a->config);
        ge_ds_catn(&bak, a->config, keep);
        st_ds_printf(&bak, ".toml.%ld.bak", (long)getpid());
        if (copy_file(a->config, bak.s, &ioe)) {
            st_err_io(e, ioe);
            ge_ds_free(&bak);
            goto out;
        }
        fprintf(stderr, "ancienne configuration gardée dans %s\n", bak.s);
        ge_ds_free(&bak);
    }
    {
        ge_ds dir = {0}, sec = {0};
        parent_or_dot(&dir, a->config, false);
        st_rs_join(&sec, dir.s, "secrets");
        ge_ds_free(&dir);
        if (mkdir_all(sec.len ? sec.s : ".", &ioe) || chmod(sec.len ? sec.s : ".", 0700)) {
            if (!ioe) ioe = errno;
            st_err_io(e, ioe);
            ge_ds_free(&sec);
            goto out;
        }
        for (size_t k = 0; k < imp.n_secrets; k++) {
            ge_ds p = {0};
            st_rs_join(&p, sec.s, imp.secrets[k].name);
            if (write_secret_file(p.s, imp.secrets[k].content, &ioe)) {
                st_err_io(e, ioe);
                ge_ds_free(&p);
                ge_ds_free(&sec);
                goto out;
            }
            ge_ds_free(&p);
        }
        int fd = open(a->config, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
        if (fd < 0 || write(fd, imp.toml.s, imp.toml.len) != (ssize_t)imp.toml.len) {
            st_err_io(e, errno);
            if (fd >= 0) close(fd);
            ge_ds_free(&sec);
            goto out;
        }
        close(fd);
        st_config c;
        if (config_load(a->config, &c, e)) {
            ge_ds_free(&sec);
            goto out;
        }
        if (validate(&c, master, e)) {
            st_config_free(&c);
            ge_ds_free(&sec);
            goto out;
        }
        size_t nout = 0;
        for (size_t k = 0; k < c.n_pipelines; k++) nout += c.pipelines[k].n_outputs;
        printf("%s écrit : %zu chaîne(s), %zu sortie(s), %zu mot(s) de passe dans %s\n", a->config, c.n_pipelines,
               nout, imp.n_secrets, sec.s);
        st_config_free(&c);
        ge_ds_free(&sec);
    }
    rc = 0;
out:
    st_rtk_import_free(&imp);
    st_rtk_settings_free(&set);
    if (owned)
        for (size_t k = 0; k < 2 * a->n_devices + 1; k++) free(owned[k]);
    free(owned);
    free(dev);
    free(ready);
    if (rcfg) {
        OPENSSL_cleanse(rcfg, strlen(rcfg));
        free(rcfg);
    }
    st_secret_free(&text);
    ge_ds_free(&m);
    return rc;
}

/* Le fichier de configuration publié en dernier marque la fin de l'initialisation.
 * Un arrêt entre les deux publications ne doit ni écraser la marque, ni bloquer la reprise. */
static int initialiser_si_absente(const char *config, st_err *e)
{
    struct stat sb;
    if (stat(config, &sb) == 0) {
        if (S_ISREG(sb.st_mode)) return 0; /* lecture et validation dans serve */
        st_err_set(e, "%s : la configuration doit être un fichier ordinaire", config);
        return -1;
    }
    int cause = errno;
    if (cause != ENOENT || lstat(config, &sb) == 0 || errno != ENOENT) {
        /* Carte abîmée, droit manquant ou lien cassé : ne rien créer. */
        st_err_io(e, cause);
        st_err_context(e, "%s : configuration illisible, rien n'a été écrit", config);
        return -1;
    }
    const char *nom = strrchr(config, '/');
    nom = nom ? nom + 1 : config;
    if (!*nom || !strcmp(nom, ".") || !strcmp(nom, "..") || !strcmp(nom, "demarrage.json")) {
        st_err_set(e, "%s : nom de configuration invalide", config);
        return -1;
    }
    const char *listen = getenv("STATION_LISTEN");
    if (!listen) listen = "0.0.0.0:8080";
    const char *colon = strrchr(listen, ':');
    if (!colon || (size_t)(colon - listen) >= 256 || !st_rust_socket_addr_ok(listen, strlen(listen))) {
        st_err_set(e, "STATION_LISTEN : adresse d'écoute invalide, IP et port attendus");
        return -1;
    }

    ge_ds parent = {0}, marque = {0}, contenu = {0};
    parent_or_dot(&parent, config, true);
    st_login *login = parent.oom ? nullptr : st_login_from_config(nullptr, false, parent.s);
    const char *ligne = login ? st_login_line(login) : nullptr;
    bool illisible = ligne && !*ligne;
    if (!login || illisible) {
        st_err_set(e, illisible ? "le mot de passe de la page est illisible (raison ci-dessus) : rien n'a été écrit. Mot de passe oublié : sudo rtkc-station --reset-password"
                               : "mémoire épuisée");
        st_login_free(login);
        ge_ds_free(&parent);
        return -1;
    }
    st_login_free(login);
    if (!parent.oom) st_rs_join(&marque, parent.s, "demarrage.json");
    ge_ds_cat(&contenu, "version = 1\n[station]\nauto_receivers = true\n[api]\nlisten = ");
    /* Pour une adresse IP numérique validée, les guillemets JSON conviennent aussi au TOML. */
    ge_json_str(&contenu, listen, strlen(listen));
    ge_ds_ch(&contenu, '\n');

    const char *cible = config;
    int r = -ENOMEM;
    if (!parent.oom && !marque.oom && !contenu.oom) {
        cible = parent.s;
        r = st_ad_create(parent.s);
        if (r >= 0) {
            int dir = r;
            static const char etat[] = "{\"masque\":false}\n";
            cible = marque.s;
            r = st_cf_publish(cible, etat, sizeof etat - 1, false);
            if (r == -EEXIST && fstatat(dir, "demarrage.json", &sb, AT_SYMLINK_NOFOLLOW) == 0 &&
                S_ISREG(sb.st_mode))
                r = 0;
            close(dir);
            if (!r) {
                cible = config;
                r = st_cf_publish(cible, contenu.s, contenu.len, false);
            }
        }
    }
    if (r) {
        st_err_io(e, -r);
        st_err_context(e, "premier démarrage : création de %s impossible", cible);
    }
    ge_ds_free(&parent);
    ge_ds_free(&marque);
    ge_ds_free(&contenu);
    return r;
}

static int cli_main(int argc, char **argv, bool master, st_cli_master_fn master_of, st_cli_serve_fn serve);

int st_cli_main(int argc, char **argv, bool master, st_cli_serve_fn serve)
{
    return cli_main(argc, argv, master, nullptr, serve);
}

int st_cli_main_unique(int argc, char **argv, st_cli_master_fn master_of, st_cli_serve_fn serve)
{
    return cli_main(argc, argv, false, master_of, serve);
}

static int cli_main(int argc, char **argv, bool master, st_cli_master_fn master_of, st_cli_serve_fn serve)
{
    /* `ProducerLeases::from_environment()?` : baux de stockage gardés toute la vie du processus
     * (et hérités par ses fils), avant toute autre chose. */
    {
        ge_ds le = {0};
        if (st_storage_leases_from_environment(&le) < 0) {
            st_err ge = {0};
            st_err_set(&ge, "%s", le.s ? le.s : "");
            st_err_print(&ge);
            st_err_free(&ge);
            ge_ds_free(&le);
            return 1;
        }
        ge_ds_free(&le);
    }
    if (argc > 1 && !strcmp(argv[1], "--launcher-guard")) {
        /* `update::launcher_guard` : ne revient que sur erreur (le script du lanceur remplace le
         * programme). */
        ge_ds m = {0};
        st_err ge = {0};
        (void)st_upd_launcher_guard(argc - 2, argv + 2, &m);
        st_err_from_alt(&ge, m.s ? m.s : "");
        st_err_print(&ge);
        st_err_free(&ge);
        ge_ds_free(&m);
        return 1;
    }
    const char *add_env = getenv("STATION_ADD_RECEIVER");
    st_cli_args a;
    st_err e = {0};
    st_cli_action act = st_cli_parse(argc, argv, getenv("STATION_CONFIG"), add_env && !strcmp(add_env, "1"), &a, &e);
    /* Programme unique : édition d'origine lue maintenant que la configuration est connue. */
    if (master_of) master = master_of(argc > 0 ? argv[0] : nullptr, a.config);
    /* Nom du programme dans l'aide : celui de l'appel pour le programme unique (la copie
     * rtkc-station-master d'une ancienne Master garde son nom), celui de l'édition sinon. */
    bool nom_master = master_of ? st_prov_argv0_master(argc > 0 ? argv[0] : nullptr) : master;
    /* Nouveau nom d'appel rtkc-station (lien posé par install.sh, docs/renommage-rtkc.md) : aide et
     * --version à ce nom ; programme unique seulement (les éditions de parité gardent le Rust). */
    bool nom_rtkc = master_of && st_prov_argv0_rtkc(argc > 0 ? argv[0] : nullptr);
    const char *bin = nom_rtkc ? ST_PROV_NOM_RTKC : nom_master ? "rtkc-station-master" : "rtkc-station";
    int rc = 0;
    switch (act) {
    case ST_CLI_VERSION:
        /* Programme unique : le nom d'appel seul décide, comme les deux anciens programmes (une
         * ancienne Master essaie la mise à jour sous le nom rtkc-station-master et attend
         * « Station de RTK Community Master » ; sous le nom rtkc-station, « Station de RTK Community »,
         * quelle que soit la provenance lue dans le dossier courant). Seule exception au nom unique
         * (compatibilité des mises à jour, décision D3). Sous le nouveau nom rtkc-station, que
         * n'emploie aucune ancienne Station : « RTKC Station ». */
        printf("%s %s\n",
               nom_rtkc ? "RTKC Station" : nom_master ? "Station de RTK Community Master" : "Station de RTK Community",
               VERSION);
        break;
    case ST_CLI_USAGE: {
        ge_ds u = {0};
        st_cli_usage(&u, bin);
        fprintf(stderr, "%s\n", u.s);
        ge_ds_free(&u);
        rc = 2;
        break;
    }
    case ST_CLI_ERROR:
        rc = (e.msg.s && !strcmp(e.msg.s, "argument non UTF-8")) ? 101 : 1;
        break;
    case ST_CLI_SIMULATE:
        if (a.n_simulate >= 2 && !strcmp(a.simulate[0], "--simulate-ublox")) {
            int r = st_cli_simulate_ublox(a.simulate[1], &e);
            rc = r < 0 ? 1 : r;
            break;
        }
        {
            int r = st_cli_simulate_firmware(a.simulate, a.n_simulate, &e);
            rc = r < 0 ? 1 : r;
        }
        break;
    case ST_CLI_UPGRADE: {
        int r = st_cli_upgrade_firmware(&a, &e);
        rc = r < 0 ? 1 : r;
        break;
    }
    case ST_CLI_RESTORE_PROFILE: {
        int r = st_cli_restore_profile(&a, &e);
        rc = r < 0 ? 1 : r;
        break;
    }
    case ST_CLI_APPLY_PROFILE: {
        int r = st_cli_apply_profile(&a, !a.apply_model, &e);
        rc = r < 0 ? 1 : r;
        break;
    }
    case ST_CLI_RESET_PASSWORD:
        rc = st_cli_reset_password(a.config, &e) ? 1 : 0;
        break;
    case ST_CLI_SEPTENTRIO_LOGIN:
        rc = cmd_septentrio_login(a.config, a.septentrio_login, &e) ? 1 : 0;
        break;
    case ST_CLI_BACKUP_KEYGEN:
        rc = cmd_backup_keygen(a.backup_keygen, &e) ? 1 : 0;
        break;
    case ST_CLI_BACKUP_READ:
        rc = cmd_backup_read(&a, &e) ? 1 : 0;
        break;
    case ST_CLI_BACKUP_NOW: {
        int r = cmd_backup_now(a.config, master, &e);
        rc = r < 0 ? 1 : r;
        if (r == 1) st_err_free(&e);
        break;
    }
    case ST_CLI_IMPORT: {
        int r = cmd_import(&a, master, &e);
        rc = r < 0 ? 1 : r;
        break;
    }
    case ST_CLI_PRINT_PROFILE:
        rc = cmd_print_profile(&a, &e) ? 1 : 0;
        break;
    case ST_CLI_ENROLL:
        rc = st_cli_enroll(a.config, a.enrollment, master, a.enrollment_attempts ? a.enrollment_attempts : 1, &e)
                 ? 1
                 : 0;
        break;
    case ST_CLI_CHECK:
        rc = cmd_check(a.config, master, &e) ? 1 : 0;
        break;
    case ST_CLI_ADD: {
        st_config c;
        if (config_load(a.config, &c, &e)) {
            st_err_context(&e, "ajout d'un récepteur : %s illisible", a.config);
            rc = 1;
            break;
        }
        int v = validate(&c, master, &e);
        st_config_free(&c);
        if (v) {
            rc = 1;
            break;
        }
        const char *listen = getenv("STATION_LISTEN");
        rc = st_cli_setup(a.config, listen ? listen : "0.0.0.0:8080", master, true, &e) ? 1 : 0;
        break;
    }
    case ST_CLI_RUN:
        rc = initialiser_si_absente(a.config, &e) ? 1 : serve(a.config);
        break;
    }
    if (st_cli_term_signal) st_err_free(&e);
    if ((rc == 1 || rc == 101) && (e.msg.len || e.n)) st_err_print(&e);
    st_err_free(&e);
    st_cli_args_free(&a);
    st_log_clear();
    if (st_cli_term_signal) {
        /* tué comme le Rust, après avoir tout rendu */
        fflush(nullptr);
        OPENSSL_cleanup(); /* atexit d'OpenSSL : pas lancé quand le signal tue le processus */
        signal(st_cli_term_signal, SIG_DFL);
        raise(st_cli_term_signal);
    }
    return rc;
}
