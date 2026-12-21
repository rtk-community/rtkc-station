/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : écrivain TOML façon toml_edit (voir oracle-station/src/m_tedit.rs). */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "station/st_tedit.h"
#include "st_th.h"

static bool h_rt(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    st_te_doc d;
    int r = st_te_parse(t, n, &d);
    if (r < 0) return false;
    if (r) {
        sb_tok(out, "E");
        return true;
    }
    ge_ds s = {0};
    bool ok = st_te_display(&d, &s);
    st_te_doc_free(&d);
    if (ok) {
        sb_tok(out, "ok");
        sb_x(out, s.s ? s.s : "", s.len);
    }
    ge_ds_free(&s);
    return ok;
}

/* Chemin : étapes `k clé` (get_mut + as_table_like_mut) et `a clé rang` (tableau de tables). */
static st_te *nav(st_te *root, tr_t *in, bool *ok, bool *inl)
{
    size_t n = tr_u(in);
    st_te *cur = root;
    *inl = false;
    for (size_t i = 0; i < n; i++) {
        bool is_k = tr_is(in, "k");
        if (!is_k && !tr_is(in, "a")) {
            *ok = false;
            return nullptr;
        }
        char *k = th_str(in);
        size_t idx = is_k ? 0 : tr_u(in);
        if (!cur) continue;
        st_te *it = st_te_get(cur, k);
        if (is_k) {
            *inl = it && st_te_is_value(it);
            cur = st_te_is_table_like(it) ? it : nullptr;
        } else {
            cur = it && it->kind == ST_TE_AOT && idx < it->n ? it->el[idx] : nullptr;
            *inl = false;
        }
    }
    return cur;
}

static bool op(st_te *root, tr_t *in, sb_t *out)
{
    uint64_t code = tr_u(in);
    bool ok = true, inl;
    st_te *t = nav(root, in, &ok, &inl);
    if (!ok) return false;
    char *k = th_str(in);
    /* Arguments (toujours présents). */
    char *s = nullptr;
    int64_t iv = 0;
    double fv = 0;
    bool bv = false;
    int64_t arr[8];
    size_t na = 0;
    size_t idx = 0;
    switch (code) {
    case 0: s = th_str(in); break;
    case 1: iv = tr_i(in); break;
    case 2: fv = tr_f(in); break;
    case 3: bv = tr_b(in); break;
    case 4:
    case 9:
        na = tr_u(in);
        if (na > 8) return false;
        for (size_t i = 0; i < na; i++) arr[i] = tr_i(in);
        break;
    case 8: idx = tr_u(in); break;
    default: break;
    }
    if (!t) {
        sb_tok(out, "nav");
        return true;
    }
    switch (code) {
    case 0: ok = st_te_insert(t, k, st_te_str(s, strlen(s))); break;
    case 1: ok = st_te_insert(t, k, st_te_int(iv)); break;
    case 2: ok = st_te_insert(t, k, st_te_float(fv)); break;
    case 3: ok = st_te_insert(t, k, st_te_bool(bv)); break;
    case 4:
    case 9: {
        st_te *a = st_te_arr();
        if (!a) return false;
        for (size_t i = 0; i < na; i++)
            if (!st_te_push(a, st_te_int(arr[i]))) {
                st_te_free(a);
                return false;
            }
        if (code == 9) {
            st_te *old = st_te_get(t, k);
            if (old && st_te_is_value(old) && !st_te_set_decor(a, &old->decor)) {
                st_te_free(a);
                return false;
            }
        }
        ok = st_te_insert(t, k, a);
        break;
    }
    case 5:
        if (inl) {
            sb_tok(out, "inl");
            return true;
        }
        ok = st_te_insert(t, k, st_te_table());
        break;
    case 6: {
        if (inl) {
            sb_tok(out, "inl");
            return true;
        }
        st_te *a = st_te_aot(), *x = st_te_table();
        if (!a || !x || !st_te_insert(x, "kind", st_te_str("ntrip", 5))) {
            st_te_free(a);
            st_te_free(x);
            return false;
        }
        if (!st_te_push(a, x)) {
            st_te_free(a);
            return false;
        }
        ok = st_te_insert(t, k, a);
        break;
    }
    case 7: {
        st_te *r = st_te_take(t, k);
        sb_b(out, r != nullptr);
        st_te_free(r);
        break;
    }
    case 8: {
        st_te *a = st_te_get(t, k);
        if (a && a->kind == ST_TE_AOT && idx < a->n) {
            st_te_free(st_te_take_at(a, idx));
            sb_tok(out, "r");
        } else {
            sb_tok(out, "-");
        }
        break;
    }
    case 10: {
        st_te *a = st_te_get(t, k);
        if (a && a->kind == ST_TE_AOT) {
            st_te *x = st_te_table();
            if (!x || !st_te_insert(x, "id", st_te_str("neuf", 4)) || !st_te_insert(x, "station", st_te_table()) ||
                !st_te_push(a, x)) {
                return false;
            }
            sb_tok(out, "p");
        } else {
            sb_tok(out, "-");
        }
        break;
    }
    default: {
        st_te *it = st_te_get(t, k);
        const char *ps;
        size_t pn;
        if (!it) {
            sb_tok(out, "none");
        } else if (st_te_as_str(it, &ps, &pn)) {
            sb_tok(out, "s");
            sb_x(out, ps, pn);
        } else if (it->kind == ST_TE_INT) {
            sb_tok(out, "i");
            sb_i(out, it->i);
        } else if (it->kind == ST_TE_ARR) {
            size_t c = 0;
            for (size_t i = 0; i < it->n; i++) c += it->el[i]->kind == ST_TE_INT;
            sb_tok(out, "a");
            sb_u(out, c);
            for (size_t i = 0; i < it->n; i++)
                if (it->el[i]->kind == ST_TE_INT) sb_i(out, it->el[i]->i);
        } else if (it->kind == ST_TE_AOT) {
            sb_tok(out, "aot");
            sb_u(out, it->n);
        } else if (st_te_is_table_like(it)) {
            sb_tok(out, "tab");
        } else {
            sb_tok(out, "val");
        }
        break;
    }
    }
    if (!ok) return false;
    sb_tok(out, "ok");
    return true;
}

static bool h_ops(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    st_te_doc d;
    if (st_te_parse(t, n, &d) != 0) return false;
    size_t k = tr_u(in);
    bool ok = true;
    for (size_t i = 0; ok && i < k; i++) ok = op(d.root, in, out);
    ge_ds s = {0};
    if (ok) ok = st_te_display(&d, &s);
    if (ok) sb_x(out, s.s ? s.s : "", s.len);
    ge_ds_free(&s);
    st_te_doc_free(&d);
    return ok;
}

const handler_t TEDIT_HANDLERS[] = {
    {"st_te_rt", h_rt},
    {"st_te_ops", h_ops},
    {nullptr, nullptr},
};
