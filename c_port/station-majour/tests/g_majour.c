/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Générateur des entrées de l'oracle des mises à jour (oracle-station-majour), sans Rust :
 * familles dans l'ordre de main.rs (`ST_GEL_SEULS` en choisit), puis m_update.rs. */
#include "g_majour.h"

sg_sortie MG_O;

static const struct {
    const char *nom;
    void (*f)(void);
} FAMILLES[] = {
    {"update", mg_update}, {"manualupd", mg_manualupd}, {"firmware", mg_firmware},
    {"rxjob", mg_rxjob},   {"unicore", mg_unicore},
};

int gel_generer(FILE *f)
{
    MG_O = (sg_sortie){.f = f};
    const char *seuls = getenv("ST_GEL_SEULS");
    for (size_t k = 0; k < SG_N(FAMILLES); k++)
        if (sg_veut(seuls, FAMILLES[k].nom)) FAMILLES[k].f();
    fprintf(stderr, "générateur des mises à jour : %llu cas écrits\n", MG_O.n);
    return MG_O.erreur ? 1 : 0;
}

/* ---- m_update.rs ------------------------------------------------------------------------- */
static const char *const VERSIONS[] = {
    "0.1.0", "0.1.1", "0.2.0", "1.0.0", "9.9.9", "0.1.0-rc.1", "0.1.0+b", "0.1.0-alpha", "0.1.1-0", "0.1.1-a.b.c",
    "0.1.1-1.2", "0.1.1-01", "00.1.0", "0.01.0", "0.1", "0.1.0.0", "", " 0.2.0", "0.2.0 ", "v0.2.0", "0.2.0-", "0.2.0+",
    "0.2.0-a..b", "0.2.0+a..b", "0.2.0+001", "0.2.0-001", "0.2.0-x-y-z", "0.2.0-\303\251", "18446744073709551615.0.0",
    "18446744073709551616.0.0", "0.2.0-rc.10", "0.2.0-rc.2", "0.2.0-rc.a", "0.2.0-RC.1", "1.2.3-0a", "1.2.3-a.1.b",
    "0.1.0-rc.1+b", "2.0.0-0.0", "2.0.0-0", "2.0.0-a-", "0.0.0", "0.1.0-alpha.beta", "1.0.0-alpha.1",
};

/* `annonce(k, bytes, version, arch)`. */
static sj *annonce(const mg_cle *k, const mg_oct *b, const char *version, const char *arch)
{
    char h[65];
    mg_sha(b->p, b->n, h);
    sj *m = sg_j(sj_obj());
    mg_set(m, "edition", mg_s("station"));
    mg_set(m, "arch", mg_s(arch));
    mg_set(m, "version", mg_s(version));
    mg_set(m, "size", mg_u(b->n));
    mg_set(m, "sha256", mg_s(h));
    mg_set(m, "published_at_utc", mg_s("2026-11-04T12:00:00Z"));
    mg_set(m, "hub_instance_id", mg_s("h"));
    sg_txt sig = {0};
    mg_signe(k, m, &sig);
    sj *r = sg_j(sj_obj());
    mg_set(r, "version", mg_s(version));
    mg_set(r, "edition", mg_s("station"));
    mg_set(r, "arch", mg_s(arch));
    mg_set(r, "size", mg_u(b->n));
    mg_set(r, "sha256", mg_s(h));
    mg_set(r, "url", mg_s("/api/v1/station/update/1/binary"));
    mg_set(r, "manifest", m);
    mg_set(r, "signature", mg_s(sg_str(&sig)));
    sg_free(&sig);
    sj *a = sg_j(sj_obj());
    mg_set(a, "update_id", mg_u(1));
    mg_set(a, "release", r);
    mg_set(a, "not_before_utc", mg_s("2026-11-04T12:00:00Z"));
    mg_set(a, "not_after_utc", mg_s("2026-11-04T14:00:00Z"));
    mg_set(a, "confirm_within_s", mg_u(300));
    return a;
}

/* `valeur(g)` de m_update.rs. */
static sj *valeur(sg_rng *g)
{
    switch (sg_below(g, 18)) {
    case 0:
        return sg_j(sj_null());
    case 1:
        return mg_i(-1);
    case 2:
        return mg_u(0);
    case 3:
        return mg_u(1);
    case 4:
        return mg_u(7);
    case 5:
        return mg_u(999999999);
    case 6:
        return mg_u(1000000000);
    case 7:
        return sg_j(sj_f64(1.5));
    case 8:
        return mg_s("1");
    case 9:
        return sg_j(sj_bool(true));
    case 10:
        return sg_j(sj_arr());
    case 11:
        return sg_j(sj_obj());
    case 12:
        return mg_u(UINT64_MAX);
    case 13:
        return mg_i(INT64_MIN);
    case 14:
        return mg_u(134217728);
    case 15:
        return mg_u(134217729);
    case 16:
        return mg_s("x");
    default:
        return mg_s("0123456789012345678901234567890123456789012345678901234567890123");
    }
}

static void pures(void)
{
    sg_rng g = {0x0b5e7a11};
    sb_t i = {0};
    for (int master = 0; master < 2; master++) {
        sb_b(&i, master);
        mg_cas("smj_upd_identity", &i);
    }
    for (int n = 0; n < 3000; n++) {
        sj *v = mg_json_aleatoire(&g, 0);
        mg_xj(&i, v);
        sj_free(v);
        mg_cas("smj_upd_canonical", &i);
    }
    mg_cle k0 = mg_cle_tirer(&g);
    const char *pk0 = k0.pk;
    size_t lpk0 = strlen(pk0);
    for (int n = 0; n < 3000; n++) {
        sg_txt s = {0};
        switch (sg_below(&g, 8)) {
        case 0:
            sg_cat(&s, pk0);
            break;
        case 1:
            sg_cat_n(&s, pk0, (size_t)sg_below(&g, lpk0));
            break;
        case 2: {
            mg_oct b = mg_nb(&g, 40);
            sg_cat(&s, "ed25519:");
            sg_b64(&s, b.p, b.n);
            mg_oct_free(&b);
            break;
        }
        case 3: {
            mg_oct b = mg_nb(&g, 48);
            sg_cat(&s, "ed25519:");
            sg_utf8_lossy(b.p, b.n, &s);
            mg_oct_free(&b);
            break;
        }
        case 4:
            mg_replace(&s, pk0, lpk0, "ed25519:", "ED25519:");
            break;
        case 5: {
            static const char C[] = {'A', '=', '/', '+', '_', '-', ' ', 'z'};
            sg_cat(&s, pk0);
            size_t at = 8 + (size_t)sg_below(&g, 44);
            s.s[at] = SG_PICK(&g, C);
            break;
        }
        case 6:
            sg_cat(&s, pk0);
            sg_cat(&s, "=");
            break;
        default: {
            uint8_t b[32];
            sg_bytes(&g, b, 32);
            sg_txt t = {0};
            sg_b64(&t, b, 32);
            sg_cat(&s, "ed25519:");
            mg_replace(&s, sg_str(&t), t.n, "=", "");
            sg_free(&t);
            break;
        }
        }
        sb_x(&i, sg_str(&s), s.n);
        sg_free(&s);
        mg_cas("smj_upd_keyvalid", &i);
    }
    mg_cle_free(&k0);
    for (int n = 0; n < 3000; n++) {
        mg_cle k = mg_cle_tirer(&g);
        sj *m0 = mg_json_aleatoire(&g, 1);
        sj *m = mg_relu(m0);
        sj_free(m0);
        uint8_t sig[64];
        mg_signe_brut(&k, m, sig);
        sg_txt ssig = {0};
        sg_cat(&ssig, "ed25519:");
        sg_b64(&ssig, sig, 64);
        sg_txt pub = {0};
        sg_cat(&pub, k.pk);
        sj *m2 = sj_clone(m);
        switch (sg_below(&g, 8)) {
        case 0: {
            mg_cle a = mg_cle_tirer(&g);
            sg_vide(&pub);
            sg_cat(&pub, a.pk);
            mg_cle_free(&a);
            break;
        }
        case 1: {
            size_t at = (size_t)sg_below(&g, 64);
            sig[at] ^= (uint8_t)(1u << sg_below(&g, 8));
            sg_vide(&ssig);
            sg_cat(&ssig, "ed25519:");
            sg_b64(&ssig, sig, 64);
            break;
        }
        case 2:
            sj_free(m2);
            m2 = mg_json_aleatoire(&g, 1);
            break;
        case 3: {
            sg_txt t = {0};
            mg_replace(&t, sg_str(&ssig), ssig.n, "ed25519:", "");
            sg_free(&ssig);
            ssig = t;
            break;
        }
        case 4: {
            mg_oct b = mg_nb(&g, 70);
            sg_vide(&ssig);
            sg_cat(&ssig, "ed25519:");
            sg_b64(&ssig, b.p, b.n);
            mg_oct_free(&b);
            break;
        }
        case 5: {
            mg_oct b = mg_nb(&g, 40);
            sg_vide(&pub);
            sg_cat(&pub, "ed25519:");
            sg_b64(&pub, b.p, b.n);
            mg_oct_free(&b);
            break;
        }
        default:
            break;
        }
        sb_x(&i, sg_str(&pub), pub.n);
        mg_xj(&i, m2);
        sb_x(&i, sg_str(&ssig), ssig.n);
        mg_cas("smj_upd_verify", &i);
        sj_free(m);
        sj_free(m2);
        sg_free(&ssig);
        sg_free(&pub);
        mg_cle_free(&k);
    }
    mg_cle k = mg_cle_tirer(&g);
    static const char *const ARCH[] = {"x86_64-gnu", "aarch64-musl", "armv7-gnu"};
    for (int n = 0; n < 4000; n++) {
        const char *cand = SG_PICK(&g, VERSIONS);
        const char *inst = SG_PICK(&g, VERSIONS);
        const char *arch = SG_PICK(&g, ARCH);
        mg_oct bytes = mg_bytes(&g, 1 + (size_t)sg_below(&g, 40));
        sj *a = annonce(&k, &bytes, cand, arch);
        mg_oct_free(&bytes);
        sg_txt cle_ = {0};
        sg_cat(&cle_, k.pk);
        const char *ed = "station", *ar = arch;
        uint64_t c = sg_below(&g, 14);
        if (c <= 4) {
        } else if (c == 5) {
            static const char *const F[] = {"update_id", "confirm_within_s"};
            sj *v = valeur(&g);
            mg_set(a, SG_PICK(&g, F), v);
        } else if (c == 6) {
            static const char *const F[] = {"version", "edition", "arch", "size", "sha256"};
            const char *f = SG_PICK(&g, F);
            mg_set(mg_get(a, "release"), f, valeur(&g));
        } else if (c == 7) {
            static const char *const F[] = {"version", "edition", "arch", "size", "sha256", "hub_instance_id"};
            const char *f = SG_PICK(&g, F);
            sj *v = valeur(&g);
            sj *rel = mg_get(a, "release");
            mg_set(mg_get(rel, "manifest"), f, sj_clone(v));
            if (sg_chance(&g, 1, 2) && strcmp(f, "hub_instance_id") != 0) mg_set(rel, f, sj_clone(v));
            sj_free(v);
            if (sg_chance(&g, 1, 2)) {
                sg_txt s = {0};
                mg_signe(&k, mg_get(rel, "manifest"), &s);
                mg_set(rel, "signature", mg_s(sg_str(&s)));
                sg_free(&s);
            }
        } else if (c == 8) {
            mg_cle autre = mg_cle_tirer(&g);
            sg_vide(&cle_);
            if (!sg_chance(&g, 1, 3)) sg_cat(&cle_, autre.pk);
            mg_cle_free(&autre);
        } else if (c == 9) {
            ed = "master";
        } else if (c == 10) {
            ar = "x86_64-musl";
        } else if (c == 11) {
            mg_set(mg_get(a, "release"), "manifest", valeur(&g));
        } else if (c == 12) {
            sj_remove(a, "confirm_within_s");
        } else {
            mg_set(mg_get(a, "release"), "signature", valeur(&g));
        }
        sj *body;
        if (sg_chance(&g, 1, 40)) {
            body = valeur(&g);
            sj_free(a);
        } else
            body = a;
        sj *relu = mg_relu(body);
        sj_free(body);
        mg_xj(&i, relu);
        sj_free(relu);
        sb_x(&i, sg_str(&cle_), cle_.n);
        sb_xs(&i, ed);
        sb_xs(&i, ar);
        sb_xs(&i, inst);
        mg_cas("smj_upd_announce", &i);
        sg_free(&cle_);
    }
    mg_cle_free(&k);
    for (int n = 0; n < 3000; n++) {
        mg_oct b = mg_nb(&g, 30);
        if (sg_chance(&g, 2, 3)) {
            uint8_t *e = malloc(b.n + 4);
            if (!e) sg_panne("mémoire");
            memcpy(e, "\177ELF", 4);
            if (b.n) memcpy(e + 4, b.p, b.n);
            free(b.p);
            b.p = e;
            b.n += 4;
        }
        char h[65];
        mg_sha(b.p, b.n, h);
        sj *m = sg_j(sj_obj());
        mg_set(m, "size", mg_u(b.n));
        mg_set(m, "sha256", mg_s(h));
        switch (sg_below(&g, 6)) {
        case 0:
            mg_set(m, "size", valeur(&g));
            break;
        case 1:
            mg_set(m, "sha256", valeur(&g));
            break;
        case 2:
            sj_free(m);
            m = valeur(&g);
            break;
        case 3:
            if (b.n > 0) b.p[sg_below(&g, b.n)] ^= 1;
            break;
        default:
            break;
        }
        sb_x(&i, b.p, b.n);
        mg_xj(&i, m);
        mg_cas("smj_upd_binary", &i);
        sj_free(m);
        mg_oct_free(&b);
    }
    sg_sb_free(&i);
}

static const char *const NOMS[] = {
    "2.0.0", "3.0.0", "1.0.0-rc.1", "2.0.0+b", "a", "", ".", "..", "../x", "a/b", "a\\b", "current", "previous", "system",
    "history", "a\n", "-a", "+a", "a b", "\303\251", "Z9.-+", "pending.json",
};

static sj *pending(sg_rng *g)
{
    sj *v;
    switch (sg_below(g, 6)) {
    case 0:
        return sg_j(sj_obj());
    case 1:
        v = sg_j(sj_obj());
        mg_set(v, "update_id", mg_u(3));
        mg_set(v, "version", mg_s("2.0.0"));
        mg_set(v, "sha256", mg_s("ab"));
        mg_set(v, "attempts", mg_u(0));
        mg_set(v, "confirm_within_s", mg_u(300));
        return v;
    case 2:
        return sg_j(sj_arr());
    case 3: {
        v = sg_j(sj_obj());
        char *a = malloc(70000);
        if (!a) sg_panne("mémoire");
        memset(a, 'a', 70000);
        mg_set(v, "x", mg_sn(a, 70000));
        free(a);
        return v;
    }
    case 4: {
        v = sg_j(sj_obj());
        mg_set(v, "origin", mg_s("manual"));
        mg_set(v, "applied_at_utc", mg_s("2026-11-04T12:00:00Z"));
        sj *z = sg_j(sj_arr());
        sg_jpush(z, mg_u(1));
        sg_jpush(z, sg_j(sj_f64(2.5)));
        sg_jpush(z, sg_j(sj_null()));
        sj *o = sg_j(sj_obj());
        mg_set(o, "\303\251", sg_j(sj_bool(true)));
        sg_jpush(z, o);
        mg_set(v, "z", z);
        return v;
    }
    default:
        v = sg_j(sj_obj());
        mg_set(v, "note", mg_s("\001\"\\"));
        return v;
    }
}

/* Lignes d'un script (tableau de chaînes). */
typedef struct {
    char **l;
    size_t n, cap;
} mg_lignes;
static void lig_push(mg_lignes *s, const char *x)
{
    if (s->n == s->cap) {
        s->cap = s->cap ? 2 * s->cap : 16;
        s->l = realloc(s->l, s->cap * sizeof *s->l);
        if (!s->l) sg_panne("mémoire");
    }
    s->l[s->n] = strdup(x);
    if (!s->l[s->n]) sg_panne("mémoire");
    s->n++;
}
static void lig_free(mg_lignes *s)
{
    for (size_t k = 0; k < s->n; k++) free(s->l[k]);
    free(s->l);
    *s = (mg_lignes){0};
}
static void lig_joindre(const mg_lignes *s, sg_txt *t)
{
    for (size_t k = 0; k < s->n; k++) {
        if (k) sg_cat(t, "\n");
        sg_cat(t, s->l[k]);
    }
}
/* Deuxième champ (séparé par des espaces) de la ligne l : [*a, *a + *n). */
static void champ2(const char *l, const char **a, size_t *n)
{
    const char *p = strchr(l, ' ');
    if (!p) {
        *a = l + strlen(l);
        *n = 0;
        return;
    }
    p++;
    const char *q = strchr(p, ' ');
    *a = p;
    *n = q ? (size_t)(q - p) : strlen(p);
}

/* Fin de `script` : opérations en double (même chemin) ou sans dossier parent écartées. */
static void dedoublonner(const mg_lignes *s, sg_txt *t)
{
    sg_txt j = {0};
    lig_joindre(s, &j);
    mg_lignes lignes = {0}, out = {0}, vus = {0};
    const char *p = sg_str(&j);
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        char *l = strndup(p, n);
        if (!l) sg_panne("mémoire");
        lig_push(&lignes, l);
        free(l);
        p += n;
        if (*p == '\n') p++;
    }
    for (size_t k = 0; k < lignes.n; k++) {
        const char *a;
        size_t n;
        champ2(lignes.l[k], &a, &n);
        char *chemin = strndup(a, n);
        if (!chemin) sg_panne("mémoire");
        bool neuf = true;
        for (size_t v = 0; v < vus.n; v++)
            if (strcmp(vus.l[v], chemin) == 0) neuf = false;
        if (neuf) {
            lig_push(&vus, chemin);
            bool parent_ok = true;
            char *sl = strrchr(chemin, '/');
            if (sl) {
                size_t dn = (size_t)(sl - chemin);
                parent_ok = false;
                for (size_t o = 0; o < out.n; o++) {
                    const char *b;
                    size_t bn;
                    champ2(out.l[o], &b, &bn);
                    if (strncmp(out.l[o], "d ", 2) == 0 && bn == dn && memcmp(b, chemin, dn) == 0) parent_ok = true;
                }
            }
            if (parent_ok) lig_push(&out, lignes.l[k]);
        }
        free(chemin);
    }
    lig_joindre(&out, t);
    lig_free(&lignes);
    lig_free(&out);
    lig_free(&vus);
    sg_free(&j);
}

/* `script(g)` de m_update.rs. */
static void script(sg_rng *g, sg_txt *t)
{
    mg_lignes s = {0};
    lig_push(&s, "d outside 755");
    lig_push(&s, "f outside/rtkc-station 644 7072657365727665");
    switch (sg_below(g, 12)) {
    case 0:
        lig_push(&s, "l base outside");
        break;
    case 1:
        lig_joindre(&s, t);
        lig_free(&s);
        return;
    case 2:
        lig_push(&s, "d base 755");
        lig_push(&s, "l base/bin ../outside");
        lig_joindre(&s, t);
        lig_free(&s);
        return;
    case 3:
        lig_push(&s, "d base 755");
        lig_push(&s, "f base/bin 644 00");
        lig_joindre(&s, t);
        lig_free(&s);
        return;
    default:
        lig_push(&s, "d base 755");
        if (sg_chance(g, 1, 5)) {
            lig_joindre(&s, t);
            lig_free(&s);
            return;
        }
        lig_push(&s, "d base/bin 755");
        break;
    }
    uint64_t n = sg_below(g, 6);
    char b[256];
    for (uint64_t k = 0; k < n; k++) {
        switch (sg_below(g, 16)) {
        case 0:
            lig_push(&s, "f base/bin/pending.json 600 7b7d");
            break;
        case 1:
            lig_push(&s, "d base/bin/pending.json 755");
            break;
        case 2:
            lig_push(&s, "l base/bin/pending.json ../../outside/rtkc-station");
            break;
        case 3: {
            static const char *const C[] = {"2.0.0", "system", "../outside", "absent", "a b", "1.0.0"};
            snprintf(b, sizeof b, "l base/bin/current %s", SG_PICK(g, C));
            lig_push(&s, b);
            break;
        }
        case 4: {
            static const char *const V[] = {"2.0.0", "1.0.0", "system"};
            const char *v = SG_PICK(g, V);
            snprintf(b, sizeof b, "d base/bin/%s 755", v);
            lig_push(&s, b);
            switch (sg_below(g, 4)) {
            case 0:
                snprintf(b, sizeof b, "f base/bin/%s/rtkc-station 755 7f454c46", v);
                lig_push(&s, b);
                break;
            case 1:
                snprintf(b, sizeof b, "l base/bin/%s/rtkc-station ../../../outside/rtkc-station", v);
                lig_push(&s, b);
                break;
            case 2:
                snprintf(b, sizeof b, "d base/bin/%s/rtkc-station 755", v);
                lig_push(&s, b);
                break;
            default:
                break;
            }
            break;
        }
        case 5:
            lig_push(&s, "l base/bin/2.0.0 ../../outside");
            break;
        case 6:
            lig_push(&s, "l base/bin/system ../../outside");
            break;
        case 7:
            lig_push(&s, "f base/bin/system 644 00");
            break;
        case 8: {
            static const char *const P[] = {"1.0.0", "x"};
            snprintf(b, sizeof b, "l base/bin/previous %s", SG_PICK(g, P));
            lig_push(&s, b);
            break;
        }
        case 9:
            lig_push(&s, "f base/bin/.update.lock 644 ");
            break;
        case 10:
            lig_push(&s, "f base/bin/.update.lock 600 ");
            break;
        case 11:
            lig_push(&s, "l base/bin/.update.lock ../../outside/rtkc-station");
            break;
        case 12:
            lig_push(&s, "d base/bin/1.0.0 755\nf base/bin/1.0.0/rtkc-station 755 7f454c4631");
            break;
        case 13:
            lig_push(&s, "d base/bin/3.0.0 755");
            break;
        case 14:
            lig_push(&s, "f base/bin/rollback.json 600 7b22726561736f6e223a2278227d");
            break;
        default:
            lig_push(&s, "d base/bin/history 755");
            break;
        }
    }
    dedoublonner(&s, t);
    lig_free(&s);
}

static void disque(void)
{
    sg_rng g = {0xa9b17e55};
    sb_t i = {0};
    for (int n = 0; n < 1500; n++) {
        sg_txt sc = {0};
        script(&g, &sc);
        const char *v0 = SG_PICK(&g, NOMS);
        sg_txt version = {0};
        if (sg_chance(&g, 1, 40)) {
            size_t l = 128 + (size_t)sg_below(&g, 2);
            for (size_t k = 0; k < l; k++) sg_cat(&version, "a");
        } else
            sg_cat(&version, v0);
        mg_oct bytes = mg_nb(&g, 20);
        sj *p = pending(&g);
        sb_x(&i, sg_str(&sc), sc.n);
        sb_x(&i, sg_str(&version), version.n);
        sb_x(&i, bytes.p, bytes.n);
        mg_xj(&i, p);
        mg_cas("smj_upd_apply", &i);
        sj_free(p);
        mg_oct_free(&bytes);
        sg_free(&version);
        sg_free(&sc);
    }
    for (int n = 0; n < 600; n++) {
        mg_lignes sc = {0};
        lig_push(&sc, "d base 755");
        lig_push(&sc, "d base/bin 755");
        static const char *const NOMJ[] = {"pending", "rollback"};
        for (int j = 0; j < 2; j++) {
            const char *nom = NOMJ[j];
            sg_txt t = {0};
            uint64_t c = sg_below(&g, 9);
            if (c == 0) continue;
            sg_catf(&t, "f base/bin/%s.json 600 ", nom);
            switch (c) {
            case 1:
                mg_hexs(&t, "{\"sha256\":\"@sha\",\"update_id\":4}");
                break;
            case 2:
                mg_hexs(&t, "{\"sha256\":\"00\"}");
                break;
            case 3:
                mg_hexs(&t, "[]");
                break;
            case 4:
                sg_vide(&t);
                sg_catf(&t, "l base/bin/%s.json ../../outside/x.json", nom);
                break;
            case 5:
                sg_vide(&t);
                sg_catf(&t, "p base/bin/%s.json", nom);
                break;
            case 6:
                sg_vide(&t);
                sg_catf(&t, "d base/bin/%s.json 755", nom);
                break;
            case 7: {
                size_t l = 65536 + (size_t)sg_below(&g, 2);
                char *b = malloc(l);
                if (!b) sg_panne("mémoire");
                memset(b, ' ', l);
                memcpy(b, "{\"sha256\":\"@sha\"}", strlen("{\"sha256\":\"@sha\"}"));
                mg_hex(&t, b, l);
                free(b);
                break;
            }
            default: {
                static const char X[] = "{\"reason\":\"x\",\"update_id\":-2, \"sha256\": \"@sha\" }";
                mg_hex(&t, X, sizeof X - 1);
                break;
            }
            }
            lig_push(&sc, sg_str(&t));
            sg_free(&t);
        }
        lig_push(&sc, "d outside 755");
        sg_txt t = {0};
        sg_cat(&t, "f outside/x.json 644 ");
        mg_hexs(&t, "{\"sha256\":\"@sha\"}");
        lig_push(&sc, sg_str(&t));
        sg_free(&t);
        sg_txt j = {0};
        lig_joindre(&sc, &j);
        sb_x(&i, sg_str(&j), j.n);
        mg_cas("smj_upd_start", &i);
        sg_free(&j);
        lig_free(&sc);
    }
    sg_sb_free(&i);
}

void mg_update(void)
{
    pures();
    disque();
}
