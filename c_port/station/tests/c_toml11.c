/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Contrôles propres au C : fins de ligne et commentaires dans une table en ligne (TOML 1.1).
 *
 * toml_parser 1.1.5 (on_inline_table_open, opt_dot_keys) admet blancs, commentaires et fins de
 * ligne entre la clé, le `=`, la valeur et la virgule d'une table en ligne, mais pas autour du
 * point d'une clé pointée. Le tirage de l'oracle actuel ne produit pas ces cas ; deux entrées
 * relevées par un ancien corpus de l'oracle (st_toml_parse, st_advice_rewrite) sont rejouées
 * ici avec les sorties de l'oracle Rust, ainsi que des cas courts vérifiés contre toml 1.2.1. */
#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_toml.h"

static const struct {
    const char *nom, *entree, *sortie;
} RELEVES[] = {
    {"st_toml_parse",
     "x22222e613d097b0a27272e2222200a3d202d332e38333039387d0a6b5f6b203d202d3439332e32383735300d0"
     "a",
     "t 2 x t 1 x61 t 1 x t 1 x fl fc00ea5d8d79d0a67 x6b5f6b fl fc07ed4999999999a"},
    {"st_advice_rewrite",
     "x232053746174696f6e2034370a0a5b73746174696f6e5d202023206ac28567e2808b0a23206e6f652034370a2"
     "0206e616d652009203d2020224d4142415345222023200961786f7577c28578710a0a5b6875625d0a75726c202"
     "0203d092268747470733a2f2f6875622e6578616d706c652e6f7267220a5b615d0a2078093d2020207b20790a2"
     "03d20312c207a2e77203d2032207d23206a710a0a232066696e0a 1 x62617365 x4155545245 x7b226f70223"
     "a22676c6f6e6173735f626961736573222c2276616c7565223a22616c69676e6564227d",
     "E x73746174696f6e2e746f6d6c203a20706173206465207461626c65205b5b706970656c696e655d5d x23205"
     "3746174696f6e2034370a0a5b73746174696f6e5d202023206ac28567e2808b0a23206e6f652034370a20206e6"
     "16d652009203d2020224d4142415345222023200961786f7577c28578710a0a5b6875625d0a75726c2020203d0"
     "92268747470733a2f2f6875622e6578616d706c652e6f7267220a5b615d0a2078093d2020207b20790a203d203"
     "12c207a2e77203d2032207d23206a710a0a232066696e0a 1 0 x"}
};

static const struct {
    const char *texte;
    bool accepte;
} COURTS[] = {
    {"a = { b\n = 1 }\n", true},
    {"a = { b.\nc = 1 }\n", false},
    {"a = { b\n.c = 1 }\n", false},
    {"a = { b # x\n = # y\n 1 # z\n , c = 2 }\n", true},
    {"a = { b =\r\n 1 }\n", true},
    {"a = { b =\r 1 }\n", false},
    {"a = { b . c = 1 }\n", true},
};

void run_c_toml11(void)
{
    for (size_t k = 0; k < sizeof COURTS / sizeof COURTS[0]; k++) {
        st_tv *t = st_toml_parse(COURTS[k].texte, strlen(COURTS[k].texte));
        C_CHECK((t != nullptr) == COURTS[k].accepte, "table en ligne TOML 1.1 : accepté ou refusé comme toml 1.2.1");
        st_tv_free(t);
    }
    st_tv *t = st_toml_parse(COURTS[3].texte, strlen(COURTS[3].texte));
    const st_tv *a = t ? st_tv_get(t, "a") : nullptr;
    int64_t b = 0, c = 0;
    C_CHECK(a && st_tv_as_i64(st_tv_get(a, "b"), &b) && st_tv_as_i64(st_tv_get(a, "c"), &c) && b == 1 && c == 2,
            "table en ligne sur plusieurs lignes, avec commentaires : a.b = 1, a.c = 2");
    st_tv_free(t);
    sb_t o = {0};
    for (size_t k = 0; k < sizeof RELEVES / sizeof RELEVES[0]; k++) {
        bool ok = gel_appeler(RELEVES[k].nom, RELEVES[k].entree, strlen(RELEVES[k].entree), &o);
        C_CHECK(ok && o.s && strcmp(o.s, RELEVES[k].sortie) == 0, "entrée relevée : sortie de l'oracle Rust");
    }
    free(o.s);
}
