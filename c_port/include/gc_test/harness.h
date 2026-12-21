/* Banc d'essai de parité : lecture du corpus de l'oracle Rust, écriture de la sortie C dans le
 * même format, comparaison octet pour octet (voir oracle/src/tok.rs pour le format). */
#ifndef GC_TEST_HARNESS_H
#define GC_TEST_HARNESS_H

#include "gnss_codec/gnss_codec.h"

#include <stdio.h>

/* ---- Lecture des jetons d'entrée ---------------------------------------------------------- */
typedef struct {
    const char *p, *end;
    bool err;
} tr_t;

void tr_init(tr_t *t, const char *s, size_t n);
/* Jeton suivant (sans le consommer si peek). */
bool tr_peek(const tr_t *t, const char **tok, size_t *len);
bool tr_tok(tr_t *t, const char **tok, size_t *len);
bool tr_done(const tr_t *t);
uint64_t tr_u(tr_t *t);
int64_t tr_i(tr_t *t);
double tr_f(tr_t *t);
bool tr_b(tr_t *t);
/* `~` : consomme le jeton et rend vrai. */
bool tr_none(tr_t *t);
/* Octets `x…` : tampon alloué par le banc (libéré à la fin du cas). */
uint8_t *tr_x(tr_t *t, size_t *len);
/* Jeton littéral attendu (code d'opération). */
bool tr_is(tr_t *t, const char *lit);

/* Allocation libérée automatiquement à la fin du cas courant. */
void *case_alloc(size_t n);

/* ---- Écriture de la sortie ---------------------------------------------------------------- */
typedef struct {
    char *s;
    size_t n, cap;
} sb_t;

void sb_tok(sb_t *b, const char *s);
void sb_u(sb_t *b, uint64_t v);
void sb_i(sb_t *b, int64_t v);
void sb_f(sb_t *b, double v);
/* Flottant calculé : tout NaN écrit 7ff8000000000000 (tolérance documentée, module geo). */
void sb_fc(sb_t *b, double v);
void sb_b(sb_t *b, bool v);
void sb_none(sb_t *b);
void sb_x(sb_t *b, const void *data, size_t n);
void sb_xs(sb_t *b, const char *s); /* chaîne NUL-terminée en `x…` */
void sb_of(sb_t *b, bool has, double v);
void sb_ob(sb_t *b, bool has, bool v);
void sb_ou(sb_t *b, bool has, uint64_t v);

/* ---- Contrôles propres au C ---------------------------------------------------------------- */
/* Échec d'un contrôle propre au C (journalisé, compté). */
void c_fail(const char *what, const char *detail);
void c_ok(void);
#define C_CHECK(cond, what)                                                                    \
    do {                                                                                       \
        if (cond)                                                                              \
            c_ok();                                                                            \
        else                                                                                   \
            c_fail(what, #cond);                                                               \
    } while (0)

/* Encodeur à tampon fourni, appelé par check_caps avec des capacités trop petites. */
typedef int (*enc_fn)(const void *ctx, uint8_t *out, size_t cap, size_t *out_len);
/* Vérifie, pour un encodeur dont la sortie complète fait `len` octets : capacité 0 (NULL),
 * len - 1 et len / 2 rendent GC_ERR_BUF avec la bonne longueur nécessaire et sans écrire
 * au-delà de la capacité (octets sentinelles). */
void check_caps(const char *what, enc_fn fn, const void *ctx, size_t len);

/* ---- Gestionnaires ------------------------------------------------------------------------- */
/* Rend false si l'entrée est mal formée. */
typedef bool (*handler_fn)(tr_t *in, sb_t *out);
typedef struct {
    const char *name;
    handler_fn fn;
} handler_t;

/* Jeux de gestionnaires du programme d'essai (terminé par nullptr), fournis par chaque
 * programme : tests/sets.c (gnss-codec), engine/tests/sets.c (gnss-engine). */
extern const handler_t *const HANDLER_SETS[];

extern const handler_t BASIC_HANDLERS[];
extern const handler_t TRANSFO_HANDLERS[];
extern const handler_t SSR_HANDLERS[];

/* Essais propres au C (pointeurs NULL, longueurs nulles, tampons trop petits…). */
void run_c_specific(void);

/* ---- Gel de la parité (sortie du Rust, c_port/gel/LISEZ-MOI.md) ----------------------------- */
/* Appelle le gestionnaire `nom` sur l'entrée `entree[0..n]` ; sa sortie remplace *sortie. Rend
 * false si le gestionnaire est inconnu ou n'a pas pu calculer. Sert au générateur des entrées du
 * corpus, quand une entrée de l'oracle est la sortie d'une fonction (trame encodée puis relue). */
bool gel_appeler(const char *nom, const char *entree, size_t n, sb_t *sortie);
/* Générateur des entrées du corpus (même suite que l'oracle Rust), défini par le programme
 * d'essai qui en a un (tests/gel_codec.c) ; GC_GEL_GENERER=<fichier> l'appelle à la place de la
 * lecture du corpus. Écrit « nom<TAB>entrée<TAB> » par cas ; rend 0 en cas de réussite. */
[[gnu::weak]] int gel_generer(FILE *f);

/* Constellation d'un indice Rust (-1 = None). */
gc_constellation cidx(int64_t i);

#endif
