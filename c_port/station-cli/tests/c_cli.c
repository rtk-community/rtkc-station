/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Gestionnaires et contrôles propres au C de l'exécutable (station-cli). */
#define _POSIX_C_SOURCE 200809L
#include <netdb.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "gc_test/harness.h"
#include "station/st_config.h"

/* Essais de parité : l'oracle Rust applique encore les limites simple/pro et l'ajout automatique
 * des récepteurs (écart voulu du 16/12/2026 : docs/migration-c/ecarts-station-tout-pro.md). Les
 * essais propres au C (c_*) remettent le comportement de production le temps de leur contrôle. */
__attribute__((constructor)) static void st_essai_mode_herite(void) { st_mode_herite_set(true); }
#include "../src/cli_int.h"
#include "../../station-reseau/tests/muet.h"

extern const handler_t CLI_HANDLERS[], RX_HANDLERS[], SETUP_HANDLERS[];
const handler_t *const HANDLER_SETS[] = {CLI_HANDLERS, RX_HANDLERS, SETUP_HANDLERS, nullptr};

static bool parent_is(const char *p, const char *want)
{
    ge_ds d = {0};
    bool some = st_rs_parent(p, &d);
    bool ok = want ? some && !strcmp(d.s ? d.s : "", want) : !some;
    ge_ds_free(&d);
    return ok;
}

static void c_paths(void)
{
    /* `Path::parent` de Rust */
    C_CHECK(parent_is("station.toml", ""), "parent d'un nom seul");
    C_CHECK(parent_is("/etc/x/station.toml", "/etc/x"), "parent absolu");
    C_CHECK(parent_is("/a", "/"), "parent sous la racine");
    C_CHECK(parent_is("/", nullptr), "racine sans parent");
    C_CHECK(parent_is("", nullptr), "chemin vide sans parent");
    C_CHECK(parent_is("a/b//", "a"), "barres finales");
    C_CHECK(parent_is("./a", "."), "point de tête");
    C_CHECK(parent_is(".", ""), "point seul");
    C_CHECK(parent_is("a/./b", "a"), "point intérieur");
    ge_ds d = {0};
    st_rs_join(&d, "", "secrets");
    C_CHECK(d.s && !strcmp(d.s, "secrets"), "join sur vide");
    ge_ds_free(&d);
    st_rs_join(&d, "/x/", "/abs");
    C_CHECK(d.s && !strcmp(d.s, "/abs"), "join absolu");
    ge_ds_free(&d);
}

static void c_err(void)
{
    st_err e = {0};
    st_err_from_alt(&e, "lecture de x: No such file or directory (os error 2)");
    ge_ds d = {0};
    st_err_debug(&d, &e);
    C_CHECK(d.s && !strcmp(d.s, "lecture de x\n\nCaused by:\n    No such file or directory (os error 2)"), "{:?} une cause");
    ge_ds_free(&d);
    st_err_context(&e, "haut");
    st_err_debug(&d, &e);
    C_CHECK(d.s && !strcmp(d.s, "haut\n\nCaused by:\n    0: lecture de x\n    1: No such file or directory (os error 2)"),
            "{:?} deux causes");
    ge_ds_free(&d);
    st_err_alt(&d, &e);
    C_CHECK(d.s && !strcmp(d.s, "haut: lecture de x: No such file or directory (os error 2)"), "{:#}");
    ge_ds_free(&d);
    st_err_free(&e);
}

static void c_args(void)
{
    char *v1[] = {"x", "--enroll-invitation", "i.json", "-c", "s.toml", "--enroll-attempts", "+3", nullptr};
    st_cli_args a;
    st_err e = {0};
    C_CHECK(st_cli_parse(7, v1, nullptr, false, &a, &e) == ST_CLI_ENROLL && a.enrollment_attempts == 3, "appairage");
    st_cli_args_free(&a);
    char *v2[] = {"x", "--enroll-invitation", "i.json", "--check", nullptr};
    C_CHECK(st_cli_parse(4, v2, nullptr, false, &a, &e) == ST_CLI_ERROR, "appairage combiné refusé");
    st_cli_args_free(&a);
    st_err_free(&e);
    char *v3[] = {"x", "--device", "/dev/a", "--device", "b=/dev/b", "--import-rtkbase", "s.conf", nullptr};
    C_CHECK(st_cli_parse(7, v3, nullptr, false, &a, &e) == ST_CLI_IMPORT && a.n_devices == 2, "reprise RTKBase");
    st_cli_args_free(&a);
    char *v4[] = {"x", "\xff", nullptr};
    C_CHECK(st_cli_parse(2, v4, nullptr, false, &a, &e) == ST_CLI_ERROR, "argument non UTF-8");
    st_cli_args_free(&a);
    st_err_free(&e);
}

/* Récepteur désigné par un nom, serveur de noms muet : délai et arrêt demandé respectés pendant la
 * résolution (la boucle de l'assistant attend la fin de ce fil). `getaddrinfo` est remplacé pour ce
 * programme : « muet » ne rend la main qu'au bout de MUET_MS, « double » a une adresse muette
 * (127.0.0.2) puis une bonne (127.0.0.1) ; aucune question ne sort. */
#define MUET_MS 3000
static atomic_int cherches, finis;

int getaddrinfo(const char *restrict nom, const char *restrict service, const struct addrinfo *restrict h,
                struct addrinfo **restrict res)
{
    (void)service;
    *res = nullptr;
    if (strcmp(nom, "double") == 0 && !(h->ai_flags & AI_NUMERICHOST)) {
        struct double_ai {
            struct addrinfo ai[2];
            struct sockaddr_in sa[2];
        } *r = calloc(1, sizeof *r);
        if (!r) return EAI_MEMORY;
        for (int i = 0; i < 2; i++) {
            r->sa[i] = (struct sockaddr_in){.sin_family = AF_INET, .sin_addr.s_addr = htonl(i ? 0x7f000001 : 0x7f000002)};
            r->ai[i] = (struct addrinfo){.ai_family = AF_INET, .ai_socktype = SOCK_STREAM, .ai_addrlen = sizeof r->sa[i],
                                         .ai_addr = (struct sockaddr *)&r->sa[i], .ai_next = i ? nullptr : &r->ai[1]};
        }
        *res = &r->ai[0];
        return 0;
    }
    if (strcmp(nom, "muet") != 0 || (h->ai_flags & AI_NUMERICHOST)) return EAI_NONAME;
    atomic_fetch_add(&cherches, 1);
    (void)nanosleep(&(struct timespec){MUET_MS / 1000, 0}, nullptr);
    atomic_fetch_add(&finis, 1);
    return EAI_AGAIN;
}

void freeaddrinfo(struct addrinfo *r) { free(r); }

/* Première adresse muette : la seconde est essayée dans le même délai ; arrêt toujours respecté. */
static void c_recepteur_double(void)
{
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t n = sizeof a;
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), fd = -1, p[2];
    bool ok = s >= 0 && bind(s, (struct sockaddr *)&a, n) == 0 && listen(s, 4) == 0 &&
              getsockname(s, (struct sockaddr *)&a, &n) == 0;
    st_muet m;
    st_muet_ouvrir(&m, ok ? a.sin_port : 0);
    C_CHECK(ok && m.ok, "récepteur à deux adresses : simulé");
    st_err e = {0};
    char cible[32];
    snprintf(cible, sizeof cible, "double:%u", (unsigned)ntohs(a.sin_port));
    C_CHECK(st_rx_tcp_open(cible, 2000, -1, &fd, &e) == 0 && fd >= 0,
            "récepteur à deux adresses : la première muette, la seconde jointe");
    if (fd >= 0) close(fd);
    if (pipe(p) == 0) {
        int64_t t0 = st_rx_now_ms();
        C_CHECK(write(p[1], "x", 1) == 1 && st_rx_tcp_open(cible, 60000, p[0], &fd, &e) == -2 &&
                    st_rx_now_ms() - t0 < 2000,
                "récepteur à deux adresses : arrêt demandé");
        close(p[0]);
        close(p[1]);
    }
    st_err_free(&e);
    st_muet_fermer(&m);
    if (s >= 0) close(s);
}

static void c_recepteur_nomme(void)
{
    st_err e = {0};
    int fd = -1, p[2];
    int64_t t0 = st_rx_now_ms();
    C_CHECK(st_rx_tcp_open("muet:5015", 200, -1, &fd, &e) == -2 && st_rx_now_ms() - t0 < MUET_MS / 2,
            "récepteur nommé : délai respecté pendant la résolution");
    if (pipe(p) == 0) {
        t0 = st_rx_now_ms();
        C_CHECK(write(p[1], "x", 1) == 1 && st_rx_tcp_open("muet:5015", 60000, p[0], &fd, &e) == -2 &&
                    st_rx_now_ms() - t0 < MUET_MS / 2,
                "récepteur nommé : arrêt demandé pendant la résolution");
        close(p[0]);
        close(p[1]);
    }
    C_CHECK(st_rx_tcp_open("inconnu:5015", 60000, -1, &fd, &e) == -1 && e.msg.len > 0, "récepteur nommé : nom inconnu");
    st_err_free(&e);
    /* Le fil de la recherche finit seul. */
    for (int i = 0; i < 100 && atomic_load(&finis) < atomic_load(&cherches); i++)
        (void)nanosleep(&(struct timespec){0, 100000000}, nullptr);
    (void)nanosleep(&(struct timespec){0, 200000000}, nullptr);
}

void c_mots_de_passe(void); /* c_mots_de_passe.c */
void c_restauration(void);  /* c_restauration.c */

void run_c_specific(void)
{
    c_mots_de_passe();
    c_restauration();
    c_recepteur_double();
    c_recepteur_nomme(); /* en dernier : attend la fin des fils de recherche des deux */
    c_paths();
    c_err();
    c_args();
}
