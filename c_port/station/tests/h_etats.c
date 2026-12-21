/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : etats.rs (journal sur un vrai dossier) et lifecycle.rs. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gc_test/harness.h"
#include "station/st_etats.h"
#include "st_th.h"

static char *opt_str(tr_t *in) { return tr_none(in) ? nullptr : th_str(in); }

static bool h_etats(tr_t *in, sb_t *out)
{
    static unsigned seq;
    char dir[128], file[192];
    mkdir("/tmp/essai-0", 0700);
    snprintf(dir, sizeof dir, "/tmp/essai-0/station-c-etats-%ld-%u", (long)getpid(), seq++);
    snprintf(file, sizeof file, "%s/%s", dir, ST_ETATS_FILE);
    unlink(file);
    rmdir(dir);
    if (mkdir(dir, 0700) != 0) return false;
    if (!tr_none(in)) {
        size_t n;
        uint8_t *b = tr_x(in, &n);
        FILE *f = fopen(file, "wb");
        if (!f) return false;
        if (n) fwrite(b, 1, n, f);
        fclose(f);
    }
    uint64_t ops = tr_u(in);
    bool ok = true;
    for (uint64_t k = 0; k < ops && ok; k++) {
        uint64_t op = tr_u(in);
        if (op == 2) {
            uint64_t m = tr_u(in);
            sj *v = st_etats_read(dir, (size_t)m);
            if (!v) {
                ok = false;
                break;
            }
            ge_ds d = {0};
            sj_write(&d, v);
            sb_x(out, d.s, d.len);
            ge_ds_free(&d);
            sj_free(v);
            continue;
        }
        char *s = th_str(in), *lv = th_str(in), *title = th_str(in), *reason = th_str(in), *cause = th_str(in),
             *todo = th_str(in);
        if (op == 1) {
            int64_t ms = tr_i(in);
            char *at = th_str(in);
            st_etats_record_event_at(dir, s, lv, title, reason, cause, todo, ms, at);
        } else if (op == 3) {
            char *link = opt_str(in);
            int64_t ms = tr_i(in);
            char *at = th_str(in);
            bool has_since = !tr_none(in);
            int64_t since = has_since ? tr_i(in) : 0;
            sb_b(out, st_etats_record_since_at(dir, s, lv, title, reason, cause, todo, link, has_since, since, ms,
                                               at));
        } else if (op == 4) {
            int64_t since = tr_i(in);
            int64_t now = tr_i(in);
            sb_b(out, st_etats_record_brief(dir, s, title, reason, cause, since, now));
        } else {
            char *link = opt_str(in);
            int64_t ms = tr_i(in);
            char *at = th_str(in);
            sb_b(out, st_etats_record_at(dir, s, lv, title, reason, cause, todo, link, ms, at));
        }
    }
    FILE *f = fopen(file, "rb");
    ge_ds d = {0};
    ge_ds_catn(&d, "", 0);
    if (f) {
        char buf[4096];
        size_t r;
        while ((r = fread(buf, 1, sizeof buf, f)) > 0) ge_ds_catn(&d, buf, r);
        fclose(f);
    }
    sb_x(out, d.s, d.len);
    ge_ds_free(&d);
    unlink(file);
    rmdir(dir);
    return ok;
}

static bool h_hub_meaning(tr_t *in, sb_t *out)
{
    uint64_t n = tr_u(in);
    const char **st = case_alloc((n + 1) * sizeof *st);
    for (uint64_t k = 0; k < n; k++) st[k] = th_str(in);
    char *err = opt_str(in);
    int network = tr_none(in) ? -1 : tr_b(in) ? 1 : 0;
    st_hub_meaning m;
    if (st_etats_hub_meaning(st, (size_t)n, err, network, &m)) {
        sb_tok(out, m.level);
        sb_xs(out, m.title);
        sb_xs(out, m.cause);
        sb_xs(out, m.todo);
        sb_xs(out, m.link);
    } else {
        sb_none(out);
    }
    return true;
}

static bool h_lifecycle(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    char *version = th_str(in);
    bool has_boot = !tr_none(in);
    int64_t boot = has_boot ? (int64_t)tr_u(in) : 0;
    st_run r;
    bool has = st_run_parse(t, n, &r);
    if (has) {
        ge_ds d = {0};
        st_run_json_pretty(&d, &r);
        sb_x(out, d.s, d.len);
        ge_ds_free(&d);
    } else {
        sb_none(out);
    }
    st_last_restart l;
    if (!st_lifecycle_classify(has ? &r : nullptr, version, has_boot, boot, &l)) return false;
    ge_ds d = {0};
    st_last_restart_json(&d, &l);
    sb_x(out, d.s, d.len);
    ge_ds_free(&d);
    st_last_restart_free(&l);
    if (has) st_run_free(&r);
    return true;
}

static bool h_fmt_ms(tr_t *in, sb_t *out)
{
    ge_ds d = {0};
    st_lifecycle_fmt_ms(&d, tr_i(in));
    sb_x(out, d.s, d.len);
    ge_ds_free(&d);
    return true;
}

static bool h_boot_ms(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    int64_t b;
    if (st_lifecycle_boot_ms(t, n, &b))
        sb_u(out, (uint64_t)b);
    else
        sb_none(out);
    return true;
}

const handler_t ETATS_HANDLERS[] = {
    {"st_etats", h_etats},
    {"st_hub_meaning", h_hub_meaning},
    {"st_lifecycle", h_lifecycle},
    {"st_fmt_ms", h_fmt_ms},
    {"st_boot_ms", h_boot_ms},
    {nullptr, nullptr},
};
