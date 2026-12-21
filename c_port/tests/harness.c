/* Banc d'essai de parité : boucle principale. Usage : test_parity [-q] corpus.txt */
#include "gc_test/harness.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- Allocations du cas courant ------------------------------------------------------------ */
static void **allocs;
static size_t n_allocs, cap_allocs;

void *case_alloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) {
        fprintf(stderr, "mémoire épuisée\n");
        exit(2);
    }
    if (n_allocs == cap_allocs) {
        size_t nc = cap_allocs ? cap_allocs * 2 : 64;
        void **q = realloc(allocs, nc * sizeof *q);
        if (!q) {
            fprintf(stderr, "mémoire épuisée\n");
            exit(2);
        }
        allocs = q;
        cap_allocs = nc;
    }
    allocs[n_allocs++] = p;
    return p;
}

static void case_free_all(void)
{
    for (size_t k = 0; k < n_allocs; k++) free(allocs[k]);
    n_allocs = 0;
}

/* ---- Jetons ---------------------------------------------------------------------------------- */
void tr_init(tr_t *t, const char *s, size_t n)
{
    t->p = s;
    t->end = s + n;
    t->err = false;
}

bool tr_peek(const tr_t *t, const char **tok, size_t *len)
{
    const char *p = t->p;
    while (p < t->end && *p == ' ') p++;
    if (p >= t->end) return false;
    const char *q = p;
    while (q < t->end && *q != ' ') q++;
    *tok = p;
    *len = (size_t)(q - p);
    return true;
}

bool tr_tok(tr_t *t, const char **tok, size_t *len)
{
    if (!tr_peek(t, tok, len)) {
        t->err = true;
        return false;
    }
    t->p = *tok + *len;
    return true;
}

bool tr_done(const tr_t *t)
{
    const char *s;
    size_t n;
    return !tr_peek(t, &s, &n);
}

static bool tok_str(tr_t *t, char *buf, size_t cap)
{
    const char *s;
    size_t n;
    if (!tr_tok(t, &s, &n) || n >= cap) {
        t->err = true;
        return false;
    }
    memcpy(buf, s, n);
    buf[n] = 0;
    return true;
}

uint64_t tr_u(tr_t *t)
{
    char b[32];
    if (!tok_str(t, b, sizeof b)) return 0;
    char *e;
    unsigned long long v = strtoull(b, &e, 10);
    if (*e || b[0] == '-') t->err = true;
    return v;
}

int64_t tr_i(tr_t *t)
{
    char b[32];
    if (!tok_str(t, b, sizeof b)) return 0;
    char *e;
    long long v = strtoll(b, &e, 10);
    if (*e) t->err = true;
    return v;
}

static int hexv(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

double tr_f(tr_t *t)
{
    const char *s;
    size_t n;
    if (!tr_tok(t, &s, &n) || n != 17 || s[0] != 'f') {
        t->err = true;
        return 0.0;
    }
    uint64_t bits = 0;
    for (size_t k = 1; k < 17; k++) {
        int h = hexv(s[k]);
        if (h < 0) t->err = true;
        bits = (bits << 4) | (uint64_t)(h & 15);
    }
    double d;
    memcpy(&d, &bits, 8);
    return d;
}

bool tr_b(tr_t *t)
{
    uint64_t v = tr_u(t);
    if (v > 1) t->err = true;
    return v == 1;
}

bool tr_none(tr_t *t)
{
    const char *s;
    size_t n;
    if (tr_peek(t, &s, &n) && n == 1 && s[0] == '~') {
        t->p = s + 1;
        return true;
    }
    return false;
}

bool tr_is(tr_t *t, const char *lit)
{
    const char *s;
    size_t n;
    if (tr_peek(t, &s, &n) && n == strlen(lit) && memcmp(s, lit, n) == 0) {
        t->p = s + n;
        return true;
    }
    return false;
}

uint8_t *tr_x(tr_t *t, size_t *len)
{
    const char *s;
    size_t n;
    *len = 0;
    if (!tr_tok(t, &s, &n) || n < 1 || s[0] != 'x' || (n - 1) % 2) {
        t->err = true;
        return case_alloc(1);
    }
    size_t m = (n - 1) / 2;
    uint8_t *b = case_alloc(m + 1);
    for (size_t k = 0; k < m; k++) {
        int a = hexv(s[1 + 2 * k]), c = hexv(s[2 + 2 * k]);
        if (a < 0 || c < 0) t->err = true;
        b[k] = (uint8_t)((a & 15) << 4 | (c & 15));
    }
    b[m] = 0;
    *len = m;
    return b;
}

/* ---- Sortie ---------------------------------------------------------------------------------- */
static void sb_raw(sb_t *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap : 256;
        while (nc < b->n + n + 1) nc *= 2;
        char *q = realloc(b->s, nc);
        if (!q) {
            fprintf(stderr, "mémoire épuisée\n");
            exit(2);
        }
        b->s = q;
        b->cap = nc;
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}

static void sb_sep(sb_t *b)
{
    if (b->n) sb_raw(b, " ", 1);
}

void sb_tok(sb_t *b, const char *s)
{
    sb_sep(b);
    sb_raw(b, s, strlen(s));
}

void sb_u(sb_t *b, uint64_t v)
{
    char t[32];
    snprintf(t, sizeof t, "%llu", (unsigned long long)v);
    sb_tok(b, t);
}

void sb_i(sb_t *b, int64_t v)
{
    char t[32];
    snprintf(t, sizeof t, "%lld", (long long)v);
    sb_tok(b, t);
}

void sb_f(sb_t *b, double v)
{
    uint64_t bits;
    memcpy(&bits, &v, 8);
    char t[32];
    snprintf(t, sizeof t, "f%016llx", (unsigned long long)bits);
    sb_tok(b, t);
}

void sb_fc(sb_t *b, double v)
{
    if (isnan(v)) {
        sb_tok(b, "f7ff8000000000000");
        return;
    }
    sb_f(b, v);
}

void sb_b(sb_t *b, bool v) { sb_tok(b, v ? "1" : "0"); }
void sb_none(sb_t *b) { sb_tok(b, "~"); }

void sb_x(sb_t *b, const void *data, size_t n)
{
    static const char H[] = "0123456789abcdef";
    const uint8_t *d = data;
    sb_sep(b);
    sb_raw(b, "x", 1);
    for (size_t k = 0; k < n; k++) {
        char two[2] = {H[d[k] >> 4], H[d[k] & 15]};
        sb_raw(b, two, 2);
    }
}

void sb_xs(sb_t *b, const char *s) { sb_x(b, s, strlen(s)); }

void sb_of(sb_t *b, bool has, double v)
{
    if (has)
        sb_f(b, v);
    else
        sb_none(b);
}

void sb_ob(sb_t *b, bool has, bool v)
{
    if (has)
        sb_b(b, v);
    else
        sb_none(b);
}

void sb_ou(sb_t *b, bool has, uint64_t v)
{
    if (has)
        sb_u(b, v);
    else
        sb_none(b);
}

/* ---- Contrôles propres au C ------------------------------------------------------------------ */
static unsigned long long c_checks, c_failures;

void c_ok(void) { c_checks++; }

void c_fail(const char *what, const char *detail)
{
    c_checks++;
    c_failures++;
    if (c_failures <= 50) fprintf(stderr, "ÉCHEC C : %s : %s\n", what, detail);
}

#define GUARD 32

void check_caps(const char *what, enc_fn fn, const void *ctx, size_t len)
{
    size_t caps[3] = {0, len ? len - 1 : 0, len / 2};
    for (int k = 0; k < 3; k++) {
        size_t cap = caps[k];
        if (k > 0 && cap == 0) continue;
        if (k == 2 && cap == caps[1]) continue;
        uint8_t *buf = malloc(cap + GUARD);
        if (!buf) exit(2);
        memset(buf, 0xA5, cap + GUARD);
        size_t need = 0;
        int rc = fn(ctx, k == 0 ? nullptr : buf, cap, &need);
        bool guard_ok = true;
        for (size_t g = cap; g < cap + GUARD; g++)
            if (buf[g] != 0xA5) guard_ok = false;
        if (len == 0 && cap == 0) {
            /* Sortie vide : capacité nulle suffisante. */
            C_CHECK(rc == GC_OK && guard_ok, what);
        } else {
            C_CHECK(rc == GC_ERR_BUF, what);
            C_CHECK(need == len, what);
            C_CHECK(guard_ok, what);
        }
        free(buf);
    }
}

gc_constellation cidx(int64_t i) { return i < 0 ? GC_CONST_NONE : (gc_constellation)i; }

/* ---- Boucle principale ------------------------------------------------------------------------ */
typedef struct {
    const char *name;
    handler_fn fn;
    unsigned long long pass, fail;
} entry_t;

static entry_t table[256];
static size_t n_table;

static void reg(const handler_t *h)
{
    for (; h->name; h++) {
        if (n_table == sizeof table / sizeof table[0]) {
            fprintf(stderr, "table des gestionnaires pleine\n");
            exit(2);
        }
        table[n_table].name = h->name;
        table[n_table].fn = h->fn;
        n_table++;
    }
}

static entry_t *find(const char *s, size_t n)
{
    for (size_t k = 0; k < n_table; k++)
        if (strlen(table[k].name) == n && memcmp(table[k].name, s, n) == 0) return &table[k];
    return nullptr;
}

bool gel_appeler(const char *nom, const char *entree, size_t n, sb_t *sortie)
{
    entry_t *e = find(nom, strlen(nom));
    if (!e) return false;
    tr_t in;
    tr_init(&in, entree, n);
    sortie->n = 0;
    if (sortie->s) sortie->s[0] = 0;
    bool ok = e->fn(&in, sortie) && !in.err && tr_done(&in);
    case_free_all();
    return ok;
}

/* Ligne suivante (sans '\n') dans un tampon qui grandit ; false en fin de fichier. */
static bool read_line(FILE *f, char **buf, size_t *cap, size_t *len)
{
    size_t n = 0;
    int c;
    bool any = false;
    while ((c = fgetc(f)) != EOF) {
        any = true;
        if (c == '\n') break;
        if (n + 1 >= *cap) {
            size_t nc = *cap ? *cap * 2 : 4096;
            char *q = realloc(*buf, nc);
            if (!q) exit(2);
            *buf = q;
            *cap = nc;
        }
        (*buf)[n++] = (char)c;
    }
    if (!any) return false;
    if (!*buf) {
        *buf = malloc(1);
        if (!*buf) exit(2);
        *cap = 1;
    }
    (*buf)[n] = 0;
    *len = n;
    return true;
}

int main(int argc, char **argv)
{
    bool quiet = false, verbose = false, c_seul = false;
    const char *path = nullptr;
    for (int k = 1; k < argc; k++) {
        if (strcmp(argv[k], "-q") == 0)
            quiet = true;
        else if (strcmp(argv[k], "-v") == 0)
            verbose = true;
        else if (strcmp(argv[k], "--c-seul") == 0)
            c_seul = true;
        else
            path = argv[k];
    }
    /* --c-seul : contrôles propres au C seulement, sans corpus (oracle Rust absent). La parité n'est
     * pas vérifiée ; le programme le dit et ne réussit que si des contrôles C ont tourné sans échec. */
    /* Gestionnaires enregistrés avant tout : les contrôles C peuvent les appeler (gel_appeler). */
    for (size_t k = 0; HANDLER_SETS[k]; k++) reg(HANDLER_SETS[k]);
    if (c_seul && !path) {
        run_c_specific();
        case_free_all();
        free(allocs);
        printf("parité : NON VÉRIFIÉE (aucun corpus : oracle Rust absent) ; contrôles propres au C : %llu, "
               "%llu échecs\n",
               c_checks, c_failures);
        bool ok = c_failures == 0 && c_checks > 0;
        printf("%s\n", ok ? "RÉSULTAT : CONTRÔLES C SEULS RÉUSSIS" : "RÉSULTAT : ÉCHEC");
        return ok ? 0 : 1;
    }
    if (!path || c_seul) {
        fprintf(stderr, "usage : %s [-q] [-v] corpus.txt | %s --c-seul\n", argv[0], argv[0]);
        return 2;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return 2;
    }
    const char *gel = getenv("GC_GEL_GENERER");
    if (gel && *gel) {
        fclose(f);
        if (!gel_generer) {
            fprintf(stderr, "GC_GEL_GENERER : ce programme n'a pas de générateur d'entrées\n");
            return 2;
        }
        FILE *g = fopen(gel, "wb");
        if (!g) {
            perror(gel);
            return 2;
        }
        int r = gel_generer(g);
        if (fclose(g) != 0) r = 1;
        free(allocs);
        printf("générateur : %s\n", r == 0 ? "entrées écrites" : "ÉCHEC");
        return r == 0 ? 0 : 1;
    }
    /* Gel de la parité (sortie du Rust, c_port/gel/LISEZ-MOI.md) : GC_HARNESS_SORTIES=<fichier>
     * fait écrire, pour chaque cas, « nom<TAB>entrée<TAB>sortie calculée par le C » (la colonne
     * attendue du corpus est alors ignorée) ; tools/gel_sommes.py compare ce fichier aux sommes
     * figées des sorties de l'oracle Rust. Un cas que le C ne sait pas calculer est écrit
     * « !ECHEC-C », qui ne peut égaler aucune sortie de l'oracle. */
    const char *sorties_chemin = getenv("GC_HARNESS_SORTIES");
    FILE *sorties = nullptr;
    if (sorties_chemin && *sorties_chemin) {
        sorties = fopen(sorties_chemin, "wb");
        if (!sorties) {
            perror(sorties_chemin);
            fclose(f);
            return 2;
        }
    }
    char *line = nullptr;
    size_t cap = 0, len = 0;
    unsigned long long total = 0, failures = 0, unknown = 0, lineno = 0;
    sb_t out = {0};
    while (read_line(f, &line, &cap, &len)) {
        lineno++;
        if (len == 0) continue;
        char *t1 = memchr(line, '\t', len);
        char *t2 = t1 ? memchr(t1 + 1, '\t', len - (size_t)(t1 + 1 - line)) : nullptr;
        if (!t1 || !t2) {
            fprintf(stderr, "ligne %llu mal formée\n", lineno);
            failures++;
            continue;
        }
        entry_t *e = find(line, (size_t)(t1 - line));
        total++;
        if (!e) {
            unknown++;
            failures++;
            if (unknown <= 10) fprintf(stderr, "fonction inconnue : %.*s\n", (int)(t1 - line), line);
            continue;
        }
        tr_t in;
        tr_init(&in, t1 + 1, (size_t)(t2 - t1 - 1));
        out.n = 0;
        if (out.s) out.s[0] = 0;
        bool ok = e->fn(&in, &out) && !in.err && tr_done(&in);
        const char *want = t2 + 1;
        size_t wlen = len - (size_t)(want - line);
        if (sorties) {
            fwrite(line, 1, (size_t)(t2 + 1 - line), sorties);
            if (ok)
                fwrite(out.s ? out.s : "", 1, out.n, sorties);
            else
                fputs("!ECHEC-C", sorties);
            fputc('\n', sorties);
        } else if (ok && (out.n != wlen || memcmp(out.s ? out.s : "", want, wlen) != 0))
            ok = false;
        if (ok) {
            e->pass++;
        } else {
            e->fail++;
            failures++;
            if (verbose) {
                fprintf(stderr, "ÉCART %s (ligne %llu)\nATTENDU\t%.*s\nOBTENU\t%s\n", e->name, lineno,
                        (int)wlen, want, out.s ? out.s : "");
            } else if (e->fail <= 3) {
                fprintf(stderr, "ÉCART %s (ligne %llu)%s\n  entrée  : %.300s\n  attendu : %.300s\n  obtenu  : %.300s\n",
                        e->name, lineno, in.err ? " [entrée mal lue]" : "", t1 + 1, want,
                        out.s ? out.s : "");
            }
        }
        case_free_all();
    }
    free(line);
    free(out.s);
    fclose(f);
    if (sorties && fclose(sorties) != 0) {
        perror(sorties_chemin);
        failures++;
    }
    run_c_specific();
    case_free_all();
    free(allocs);
    if (!quiet) {
        printf("%-28s %10s %8s\n", "fonction", "identiques", "écarts");
        for (size_t k = 0; k < n_table; k++)
            if (table[k].pass || table[k].fail)
                printf("%-28s %10llu %8llu\n", table[k].name, table[k].pass, table[k].fail);
    }
    /* GC_HARNESS_MIS_A_PART=a,b (avec GC_HARNESS_SORTIES) : fonctions mises à part du gel des
     * oracles (station/geler_oracles.py, SPECIAUX), absentes du corpus refait : pas « sans cas ». */
    const char *mis = sorties ? getenv("GC_HARNESS_MIS_A_PART") : nullptr;
    size_t unused = 0;
    for (size_t k = 0; k < n_table; k++)
        if (!table[k].pass && !table[k].fail) {
            if (mis && *mis) {
                size_t l = strlen(table[k].name);
                bool trouve = false;
                for (const char *p = mis; *p;) {
                    const char *v = strchr(p, ',');
                    size_t n = v ? (size_t)(v - p) : strlen(p);
                    if (n == l && memcmp(p, table[k].name, l) == 0) trouve = true;
                    if (!v) break;
                    p = v + 1;
                }
                if (trouve) continue;
            }
            unused++;
            fprintf(stderr, "gestionnaire sans cas dans le corpus : %s\n", table[k].name);
        }
    /* GC_HARNESS_PARTIEL=1 (avec GC_HARNESS_SORTIES) : corpus d'une partie seulement (gel des oracles
     * de la Station, une partie rejouée sous une horloge figée) ; tools/gel_sommes.py vérifie ensuite,
     * sur le corpus réuni, que chaque fonction figée est bien là. */
    const char *partiel = getenv("GC_HARNESS_PARTIEL");
    if (sorties && partiel && strcmp(partiel, "1") == 0) unused = 0;
    bool all_ok = failures == 0 && c_failures == 0 && unused == 0 && total > 0;
    if (sorties) {
        /* Rien n'est comparé ici : seulement les cas que le C n'a pas su calculer. */
        printf("sorties du C : %llu cas écrits (%llu non calculés) ; contrôles propres au C : %llu, %llu échecs\n",
               total, failures, c_checks, c_failures);
        printf("%s\n", all_ok ? "RÉSULTAT : SORTIES ÉCRITES (à comparer au gel)" : "RÉSULTAT : ÉCHEC");
        return all_ok ? 0 : 1;
    }
    printf("parité : %llu cas comparés, %llu écarts ; contrôles propres au C : %llu, %llu échecs\n",
           total, failures, c_checks, c_failures);
    printf("%s\n", all_ok ? "RÉSULTAT : IDENTIQUE" : "RÉSULTAT : ÉCHEC");
    return all_ok ? 0 : 1;
}
